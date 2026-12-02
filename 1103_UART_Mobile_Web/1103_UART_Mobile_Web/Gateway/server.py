#!/usr/bin/env python3
"""STM32 UART to phone web gateway. Serial owns acquisition; HTTP reads cache."""
from __future__ import annotations
import argparse, collections, datetime as dt, json, math, queue, socket, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent
PAGE = ROOT / 'static' / 'index.html'

def parse_line(line: str):
    fields = line.strip().split(',')
    if len(fields) == 5 and fields[0] == 'ENV' and fields[4] == 'OK':
        seq = int(fields[1]); temp = float(fields[2]); hum = float(fields[3])
        if not (math.isfinite(temp) and math.isfinite(hum) and -40 <= temp <= 80 and 0 <= hum <= 100):
            raise ValueError('ENV value outside DHT11 range')
        return {'kind':'ENV','seq':seq,'temperature':temp,'humidity':hum}
    if len(fields) == 3 and fields[0] == 'ERR':
        return {'kind':'ERR','source':fields[1],'code':fields[2]}
    if len(fields) == 2 and fields[0] == 'ACK':
        return {'kind':'ACK','count':int(fields[1])}
    if len(fields) == 2 and fields[0] == 'TIME' and fields[1] in ('OK','INVALID'):
        return {'kind':'TIME','result':fields[1]}
    if line.strip() == 'Hello World! Lab7':
        return {'kind':'BOOT'}
    raise ValueError('unsupported UART record')

def clock_packet(now: dt.datetime) -> bytes:
    if not 2000 <= now.year <= 2099: raise ValueError('device protocol supports 2000–2099')
    return bytes((now.year-2000,now.month,now.day,now.isoweekday(),now.hour,now.minute,now.second))

class GatewayState:
    def __init__(self):
        self.lock=threading.RLock(); self.history=collections.deque(maxlen=180)
        self.connected=False; self.sensor_status='waiting'; self.last_error=None
        self.last_valid=None; self.last_rx=None; self.sync={'state':'idle','message':'尚未校时','updated_at':None}
        self.commands=queue.Queue(); self.events=collections.deque(maxlen=80)
    def event(self,text):
        with self.lock: self.events.append({'at':dt.datetime.now().astimezone().isoformat(timespec='seconds'),'message':str(text)[:240]})
    def receive(self,line):
        try: msg=parse_line(line)
        except (ValueError,OverflowError) as e: self.event(f'忽略串口行 {line[:160]!r}: {e}'); return
        now=dt.datetime.now().astimezone()
        with self.lock:
            self.last_rx=now
            if msg['kind']=='ENV':
                point={'seq':msg['seq'],'temperature':msg['temperature'],'humidity':msg['humidity'],'received_at':now.isoformat(timespec='seconds')}
                self.history.append(point);self.last_valid=point;self.sensor_status='ok';self.last_error=None
            elif msg['kind']=='ERR':
                if msg['source']=='DHT11':self.sensor_status='error';self.last_error=f"{msg['source']}:{msg['code']}"
                else:self.event(f"设备报告 {msg['source']}:{msg['code']}")
            elif msg['kind']=='TIME' and self.sync['state']=='waiting':
                self.sync={'state':'success' if msg['result']=='OK' else 'failed','message':'开发板已确认时间' if msg['result']=='OK' else '开发板拒绝了日期','updated_at':now.isoformat(timespec='seconds')}
            elif msg['kind']=='BOOT':
                self.sync={'state':'idle','message':'设备刚复位；请重新校时','updated_at':now.isoformat(timespec='seconds')}
    def snapshot(self):
        now=dt.datetime.now().astimezone()
        with self.lock:
            age=(now-dt.datetime.fromisoformat(self.last_valid['received_at'])).total_seconds() if self.last_valid else None
            stale=age is None or age>7
            return {'connected':self.connected,'status':'disconnected' if not self.connected else ('stale' if stale else ('error' if self.sensor_status=='error' else ('waiting' if not self.last_valid else 'ok'))),
                'sensor_status':self.sensor_status,'sensor_error':self.last_error,'sample':dict(self.last_valid) if self.last_valid else None,
                'age_seconds':round(age,1) if age is not None else None,'stale':stale,'received_at':self.last_valid['received_at'] if self.last_valid else None,
                'history':list(self.history),'sync':dict(self.sync),'computer_time':now.isoformat(timespec='seconds'),
                'events':list(self.events)[-12:]}

class SerialWorker(threading.Thread):
    def __init__(self,state,port,baud=115200,serial_module=None):
        super().__init__(daemon=True); self.state=state;self.port=port;self.baud=baud;self.serial_module=serial_module;self.stop_event=threading.Event();self.ser=None
    def stop(self): self.stop_event.set()
    def run(self):
        while not self.stop_event.is_set():
            try:
                module=self.serial_module
                if module is None:
                    import serial as module
                with module.Serial(self.port,self.baud,timeout=.1,write_timeout=.5) as ser:
                    self.ser=ser
                    with self.state.lock:self.state.connected=True
                    self.state.event(f'串口 {self.port} 已连接')
                    buf=bytearray()
                    while not self.stop_event.is_set():
                        try: job=self.state.commands.get_nowait()
                        except queue.Empty: job=None
                        if job is not None:
                            try:self._sync(ser,job)
                            finally:self.state.commands.task_done()
                        data=ser.read(256)
                        if data:
                            buf.extend(data)
                            if len(buf)>4096:buf.clear();self.state.event('UART line buffer reset')
                            while b'\n' in buf:
                                raw,_,rest=buf.partition(b'\n');buf[:]=rest
                                self.state.receive(raw.decode('ascii','replace').rstrip('\r'))
            except Exception as e:
                with self.state.lock:self.state.connected=False
                self.ser=None;self.state.event(f'串口断开/连接失败：{e}')
                self.stop_event.wait(2)
    def _until_time(self,ser,deadline,want):
        buf=bytearray()
        while time.monotonic()<deadline and not self.stop_event.is_set():
            data=ser.read(128)
            if not data:continue
            buf.extend(data)
            while b'\n' in buf:
                raw,_,rest=buf.partition(b'\n');buf[:]=rest
                line=raw.decode('ascii','replace').strip()
                if line.startswith('TIME,'):
                    msg=self.state.receive(line)
                    try: parsed=parse_line(line)
                    except ValueError: continue
                    if parsed['kind']=='TIME':
                        if parsed['result']==want:return parsed['result']
                        raise RuntimeError(f"expected TIME,{want}, received TIME,{parsed['result']}")
                else:self.state.receive(line)
        raise TimeoutError(f'time confirmation {want} timed out')
    def _sync(self,ser,job):
        deadline=time.monotonic()+3.0
        with self.state.lock:self.state.sync={'state':'waiting','message':'正在探测七字节边界并等待开发板确认','updated_at':dt.datetime.now().astimezone().isoformat(timespec='seconds')}
        try:
            ser.write(b'\xff'*7);ser.flush()
            n=0
            while time.monotonic()<deadline:
                data=ser.read(128)
                if not data:continue
                for line in data.decode('ascii','replace').splitlines():
                    if line.startswith('TIME,'):
                        p=parse_line(line)
                        if p['result']!='INVALID':raise RuntimeError('探测包未按预期被拒绝')
                        break
                    if line.startswith('ACK,'):n+=1
                    else:self.state.receive(line)
                else:continue
                break
            else:raise TimeoutError('boundary probe did not return TIME,INVALID')
            fill=n%7
            if fill:
                ser.write(b'\xff'*fill);ser.flush()
                # Consume the one completion produced while filling to boundary.
                self._until_time(ser,deadline,'INVALID')
            packet=clock_packet(dt.datetime.now().astimezone().replace(tzinfo=None))
            ser.write(packet);ser.flush()
            self._until_time(ser,deadline,'OK')
            with self.state.lock:self.state.sync={'state':'success','message':f'开发板 TIME,OK 已确认（探测 {n} 字节，补齐 {fill} 字节）','updated_at':dt.datetime.now().astimezone().isoformat(timespec='seconds')}
        except Exception as e:
            with self.state.lock:self.state.sync={'state':'failed','message':str(e),'updated_at':dt.datetime.now().astimezone().isoformat(timespec='seconds')}
            self.state.event(f'校时失败：{e}')

class Handler(BaseHTTPRequestHandler):
    state=None
    def log_message(self,*args):pass
    def reply(self,status,body):
        data=json.dumps(body,ensure_ascii=False).encode();self.send_response(status);self.send_header('Content-Type','application/json; charset=utf-8');self.send_header('Cache-Control','no-store');self.send_header('Content-Length',str(len(data)));self.end_headers();self.wfile.write(data)
    def do_GET(self):
        if self.path=='/api/data':return self.reply(200,self.state.snapshot())
        if self.path not in ('/','/index.html'):return self.reply(404,{'error':'not found'})
        data=PAGE.read_bytes();self.send_response(200);self.send_header('Content-Type','text/html; charset=utf-8');self.send_header('Content-Length',str(len(data)));self.send_header('Cache-Control','no-store');self.end_headers();self.wfile.write(data)
    def do_POST(self):
        if self.path!='/api/sync':return self.reply(404,{'error':'not found'})
        if self.state.commands.full():return self.reply(409,{'error':'校时任务队列已满'})
        self.state.commands.put(object());return self.reply(202,{'queued':True,'message':'已排队；请等待开发板 TIME 确认','sync':self.state.snapshot()['sync']})

def local_addresses():
    found=set()
    try:
        for item in socket.getaddrinfo(socket.gethostname(),None,socket.AF_INET):
            a=item[4][0]
            if not a.startswith(('127.','169.254.')):found.add(a)
    except OSError:pass
    return sorted(found)

def main():
    ap=argparse.ArgumentParser();ap.add_argument('--port',default='');ap.add_argument('--baud',type=int,default=115200);ap.add_argument('--http',type=int,default=8765);ap.add_argument('--host',default='0.0.0.0');ap.add_argument('--list',action='store_true');ap.add_argument('--no-serial',action='store_true',help='仅用于API/网页检查，状态会显示断开')
    args=ap.parse_args()
    try:
        import serial
        from serial.tools import list_ports
    except ImportError:serial=None;list_ports=None
    if args.list:
        if list_ports:
            for p in list_ports.comports():print(p.device,p.description)
        else:print('pyserial未安装；安装依赖后可列出COM端口')
        return
    if not args.no_serial and not args.port:ap.error('请指定 --port COMx，或使用 --no-serial 做离线网页检查')
    state=GatewayState();worker=None
    if not args.no_serial:
        worker=SerialWorker(state,args.port,args.baud);worker.start()
    Handler.state=state;server=ThreadingHTTPServer((args.host,args.http),Handler)
    print(f'网页/API: http://127.0.0.1:{args.http}/')
    for ip in local_addresses():print(f'局域网手机访问: http://{ip}:{args.http}/')
    print(f'串口: {args.port or "关闭"} @ {args.baud}; 停止服务按 Ctrl+C')
    try:server.serve_forever(poll_interval=.2)
    except KeyboardInterrupt:pass
    finally:
        server.server_close()
        if worker:worker.stop();worker.join(timeout=2)

if __name__=='__main__':main()
