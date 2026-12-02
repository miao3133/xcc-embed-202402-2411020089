"""Host tests load compiled production C; these are not on-board measurements."""
import calendar
import datetime
import ctypes as C
from pathlib import Path
import subprocess
import sys

root=Path(__file__).resolve().parents[1]
clang=Path(sys.argv[1]) if len(sys.argv)>1 else Path(r'D:\Program Files\MATLAB\R2025a\toolbox\sldrt\clang\win64\clang.exe')
out=root/'Tests/host_logic.dll'
objects=[]
for source in [root/'Core/Src/clock_protocol.c',root/'Core/Src/dht11.c',root/'Tests/host_exports.c']:
 obj=root/'Tests'/('host_'+source.stem+'.obj');objects.append(str(obj))
 cmd=[str(clang),'-std=c99','-O1','-ffreestanding','-fno-stack-protector','-c',
      '-I'+str(root/'Core/Inc'),'-I'+str(root/'Tests'),'-include',str(root/'Tests/host_hal.h'),str(source),'-o',str(obj)]
 subprocess.run(cmd,check=True)
subprocess.run([str(clang.with_name('lld.exe')),'-flavor','link','/dll','/noentry','/nodefaultlib','/out:'+str(out)]+objects,check=True)
lib=C.CDLL(str(out))
class Clock(C.Structure):
 _fields_=[(n,C.c_uint8) for n in ['year','month','day','weekday','hour','minute','second']]
class Parser(C.Structure):
 _fields_=[('bytes',C.c_uint8*7),('pos',C.c_uint8),('ack',C.c_uint8)]
class Sensor(C.Structure):
 _fields_=[('attempts',C.c_uint32),('successes',C.c_uint32),('failures',C.c_uint32),('raw',C.c_uint8*5),('valid',C.c_uint8),('status',C.c_uint8)]
lib.test_validate.argtypes=[C.POINTER(Clock)]
lib.test_push.argtypes=[C.POINTER(Parser),C.c_uint8,C.POINTER(Clock)]
lib.test_tick.argtypes=[C.POINTER(Clock)]
lib.test_sensor_init.argtypes=[C.c_uint32]
lib.test_sensor_task.argtypes=[C.c_uint32]
lib.test_edge.argtypes=[C.c_uint32,C.c_int]
lib.test_sensor_state.argtypes=[C.POINTER(Sensor)]
checks=0
def check(ok,msg):
 global checks
 checks+=1
 if not ok:raise AssertionError(msg)
def vals(v):return bytes(v)

# Independent Python calendar oracle for the entire supported year/month range.
for y in range(100):
 for m in range(1,13):
  maximum=calendar.monthrange(2000+y,m)[1]
  for d in range(33):
   check(bool(lib.test_validate(C.byref(Clock(y,m,d,1,0,0,0))))==(1<=d<=maximum),'calendar')
for field,invalid in [(0,100),(1,0),(1,13),(2,0),(3,0),(3,8),(4,24),(5,60),(6,60)]:
 b=[26,11,28,6,9,41,33];b[field]=invalid
 check(lib.test_validate(C.byref(Clock(*b)))==0,'range')
p=Parser();state=Clock(0,1,1,1,0,0,0)
packet=[26,11,28,6,9,41,33]
for i,b in enumerate(packet):
 before=vals(state);r=lib.test_push(C.byref(p),b,C.byref(state))
 check(r==(1 if i==6 else 0),'partial frame result')
 if i<6:check(vals(state)==before,'no partial commit')
check(vals(state)==bytes(packet),'T2 valid packet')
for bad in [[26,13,28,6,9,41,33],[26,2,30,1,9,41,33],[26,11,28,0,9,41,33]]:
 before=vals(state)
 for b in bad:r=lib.test_push(C.byref(p),b,C.byref(state))
 check(r==-1 and vals(state)==before,'T3-T5 rejected atomically')
p=Parser()
for i in range(280):
 r=lib.test_push(C.byref(p),packet[i%7],C.byref(state))
 check(p.ack==(i+1)%256,'T8 ACK sequence/wrap')
 check(r==(1 if i%7==6 else 0),'T8 framing through ACK wrap')
check(p.pos==0 and p.ack==24,'T8 final position')
v=Clock(26,11,28,6,23,59,59);lib.test_tick(C.byref(v))
check(vals(v)==bytes([26,11,29,7,0,0,0]),'midnight advances date and weekday')
for _ in range(10):lib.test_tick(C.byref(v))
check(v.second==10,'10 independent seconds')
date=datetime.date(2000,1,1)
while date<datetime.date(2099,12,31):
 v=Clock(date.year-2000,date.month,date.day,date.isoweekday(),23,59,59)
 lib.test_tick(C.byref(v))
 date+=datetime.timedelta(days=1)
 check(vals(v)==bytes([date.year-2000,date.month,date.day,date.isoweekday(),0,0,0]),'calendar rollover oracle')
v=Clock(99,12,31,4,23,59,59);before=vals(v);lib.test_tick(C.byref(v))
check(vals(v)==before,'2099 protocol limit saturates without false year wrap')

def sensor():
 s=Sensor();lib.test_sensor_state(C.byref(s));return s
def edge(us,high):lib.test_edge((us*168)&0xffffffff,high)
def pulses(raw,base_us=100000,response=80,bad_bit=False):
 t=base_us;edge(t,0);t+=80;edge(t,1);t+=response;edge(t,0)
 for i in range(40):
  t+=50;edge(t,1)
  width=70 if raw[i//8]&(1<<(7-i%8)) else 28
  if bad_bit and i==5:width=120
  t+=width;edge(t,0)
 return t
def start(ms):
 lib.test_sensor_task(ms);lib.test_sensor_task((ms+20)&0xffffffff)
lib.test_sensor_init(0)
lib.test_sensor_task(2099);check(sensor().attempts==0,'power-on wait')
start(2100);check(sensor().attempts==1,'first attempt')
raw=[53,0,10,1,64];pulses(raw);lib.test_sensor_task(2126)
s=sensor();check(s.successes==1 and s.valid and not s.status and list(s.raw)==raw,'valid 40-bit sample')
lib.test_sensor_task(4225);check(sensor().attempts==1,'2.1s since completion')
start(4226);pulses([53,0,10,1,65]);lib.test_sensor_task(4252)
s=sensor();check(s.status==3 and s.failures==1 and s.valid and list(s.raw)==raw,'bad checksum retains last data')
start(6352);lib.test_sensor_task(6382)
s=sensor();check(s.status==1 and s.failures==2 and list(s.raw)==raw,'missing sensor times out and retains data')
start(8482);pulses(raw,bad_bit=True);lib.test_sensor_task(8508)
check(sensor().status==2,'malformed data pulse')
start(10608);pulses(raw,response=10);lib.test_sensor_task(10634)
check(sensor().status==2,'malformed response pulse')
start(12734);pulses(raw,base_us=25565280);lib.test_sensor_task(12760)
check(sensor().status==0 and sensor().successes==2,'DWT wrap and recovery')
lib.test_sensor_init(0xfffffff0)
lib.test_sensor_task((0xfffffff0+2099)&0xffffffff);check(sensor().attempts==0,'tick wrap before wait')
start((0xfffffff0+2100)&0xffffffff);check(sensor().attempts==1,'tick wrap starts sample')
lib.test_sensor_init(0);start(2100);lib.test_sensor_task(2130)
check(not sensor().valid and sensor().status==1,'first failure never fabricates data')
print(f'PASS: {checks} checks; production C calendar, packet/ACK, clock and asynchronous DHT11 logic.')
print('Hardware not simulated: physical UART, NVIC latency, GPIO electrical timing, LCD, FSMC, buttons, flashing.')
