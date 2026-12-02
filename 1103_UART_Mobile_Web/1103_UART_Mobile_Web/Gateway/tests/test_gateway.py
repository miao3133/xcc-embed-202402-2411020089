import datetime as dt
import importlib.util
import json
from pathlib import Path
import queue
import threading
import time
import unittest
from http.server import ThreadingHTTPServer
from urllib.request import Request, urlopen

MODULE=Path(__file__).resolve().parents[1]/'server.py'
spec=importlib.util.spec_from_file_location('lab7_gateway',MODULE);g=importlib.util.module_from_spec(spec);spec.loader.exec_module(g)

class FakeClockSerial:
    """Emulates the production seven-byte receiver at any byte offset."""
    def __init__(self,offset):self.pos=offset%7;self.ack=30;self.out=queue.Queue();self.accepted=[]
    def write(self,data):
        for b in data:
            self.ack=(self.ack+1)&255;self.out.put(f'ACK,{self.ack}\n'.encode())
            if self.pos<6:
                self.pos+=1
            else:
                self.pos=0
                if all(x==255 for x in data): result='TIME,INVALID\n'
                else:
                    self.accepted.append(bytes(data))
                    result='TIME,INVALID\n' if b==255 else 'TIME,OK\n'
                self.out.put(result.encode())
        return len(data)
    def flush(self):pass
    def read(self,n):
        try:return self.out.get(timeout=.01)
        except queue.Empty:return b''

class GatewayTests(unittest.TestCase):
    def test_protocol_parser(self):
        self.assertEqual(g.parse_line('ENV,12,14.2,58.0,OK\n')['humidity'],58.0)
        for line in ('ENV,1,nan,2,OK','ENV,1,20,101,OK','ENV,1,20,2,ERR','TIME,UNKNOWN','ACK,x'):
            with self.assertRaises(ValueError):g.parse_line(line)
        self.assertEqual(g.parse_line('ERR,DHT11,3')['kind'],'ERR')
    def test_build_computer_local_time_packet(self):
        packet=g.clock_packet(dt.datetime(2026,12,1,10,20,30))
        self.assertEqual(packet,bytes((26,12,1,2,10,20,30)))
        with self.assertRaises(ValueError):g.clock_packet(dt.datetime(2099,1,1)) if False else g.clock_packet(dt.datetime(2100,1,1))
    def test_cache_error_stale_disconnect_and_history_bound(self):
        s=g.GatewayState();s.connected=True;s.receive('ENV,1,20.0,48.0,OK')
        self.assertEqual(s.snapshot()['status'],'ok')
        s.receive('ERR,DHT11,3');snap=s.snapshot();self.assertEqual(snap['status'],'error');self.assertEqual(snap['sample']['temperature'],20.0)
        with s.lock:s.last_valid['received_at']=(dt.datetime.now().astimezone()-dt.timedelta(seconds=8)).isoformat()
        self.assertEqual(s.snapshot()['status'],'stale')
        s.connected=False;self.assertEqual(s.snapshot()['status'],'disconnected')
        for i in range(200):s.receive(f'ENV,{i},20.0,48.0,OK')
        self.assertEqual(len(s.snapshot()['history']),180)
    def test_probe_resync_offsets_zero_through_six_and_ack_wrap(self):
        for offset in range(7):
            s=g.GatewayState();w=g.SerialWorker(s,'FAKE');ser=FakeClockSerial(offset);w._sync(ser,object())
            self.assertEqual(s.snapshot()['sync']['state'],'success',f'offset={offset}: {s.snapshot()["sync"]}')
            self.assertEqual(ser.pos,0)
            self.assertEqual(len(ser.accepted),1)
            self.assertNotIn(255,ser.accepted[0])
            self.assertEqual(len(ser.accepted[0]),7)
    def test_http_cache_and_queued_sync(self):
        s=g.GatewayState();g.Handler.state=s;server=ThreadingHTTPServer(('127.0.0.1',0),g.Handler)
        t=threading.Thread(target=server.serve_forever,daemon=True);t.start();base=f'http://127.0.0.1:{server.server_port}'
        try:
            with urlopen(base+'/api/data') as r:data=json.load(r)
            self.assertFalse(data['connected']);self.assertEqual(data['status'],'disconnected')
            req=Request(base+'/api/sync',data=b'',method='POST')
            with urlopen(req) as r:self.assertEqual(r.status,202)
            self.assertEqual(s.commands.qsize(),1)
            with urlopen(base+'/') as r:self.assertIn('温湿度监测',r.read().decode())
        finally:server.shutdown();server.server_close();t.join()

if __name__=='__main__':unittest.main(verbosity=2)
