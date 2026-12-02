"""Rebuild with the installed Keil ARM Compiler 6 command-line tools.
Useful if the legacy uVision GUI fails to start on Windows 11.
Python standard library only. No downloads and no flashing.
"""
from pathlib import Path
import argparse
import subprocess
import xml.etree.ElementTree as ET

def main():
 parser=argparse.ArgumentParser()
 parser.add_argument('--toolchain',default=r'E:\Keil_v5\ARM\ARMCLANG\bin')
 args=parser.parse_args()
 root=Path(__file__).resolve().parents[1];mdk=root/'MDK-ARM';tool=Path(args.toolchain)
 objects=mdk/'Objects';listing=mdk/'Listings';evidence=root/'Evidence'
 for d in (objects,listing,evidence):d.mkdir(exist_ok=True)
 paths=ET.parse(mdk/'Lab7_SerialWeb.uvprojx').findall('.//Groups/Group/Files/File/FilePath')
 sources=[(mdk/p.text.replace('\\','/')).resolve() for p in paths]
 includes=[root/s for s in ['Core/Inc','Drivers/STM32F4xx_HAL_Driver/Inc','Drivers/STM32F4xx_HAL_Driver/Inc/Legacy','Drivers/CMSIS/Device/ST/STM32F4xx/Include','Drivers/CMSIS/Include']]
 with (evidence/'arm_compiler_build.log').open('w',encoding='utf-8') as log:
  def run(command):
   log.write('COMMAND: '+subprocess.list2cmdline([str(x) for x in command])+'\n');log.flush()
   result=subprocess.run([str(x) for x in command],cwd=mdk,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,errors='replace')
   log.write(result.stdout);log.flush()
   print(result.stdout,end='')
   if result.returncode:raise RuntimeError(f'{command[0]} exited {result.returncode}')
  run([tool/'armclang.exe','--version'])
  objs=[]
  for source in sources:
   obj=objects/(source.stem+'.o');objs.append(obj)
   print('Compiling',source.name)
   if source.suffix.lower()=='.s':
    run([tool/'armasm.exe','--cpu','Cortex-M4.fp','--apcs=interwork','--pd','__MICROLIB SETA 1','-g','-o',obj,source])
   else:
    run([tool/'armclang.exe','--target=arm-arm-none-eabi','-mcpu=cortex-m4','-mfpu=fpv4-sp-d16','-mfloat-abi=hard','-std=c99','-O1','-g','-Wall','-funsigned-char','-fshort-enums','-fshort-wchar','-ffunction-sections','-D__MICROLIB','-DUSE_HAL_DRIVER','-DSTM32F407xx',*[f'-I{x}' for x in includes],'-c',source,'-o',obj])
  scatter=mdk/'Lab7_SerialWeb.sct'
  scatter.write_text('''LR_IROM1 0x08000000 0x00080000 {
 ER_IROM1 0x08000000 0x00080000 {
  *.o (RESET, +First)
  *(InRoot$$Sections)
  .ANY (+RO)
  .ANY (+XO)
 }
 RW_IRAM1 0x20000000 0x00020000 { .ANY (+RW +ZI) }
}
''')
  axf=objects/'Lab7_SerialWeb.axf'
  run([tool/'armlink.exe','--cpu','Cortex-M4.fp','--library_type=microlib','--strict','--scatter',scatter,'--summary_stderr','--info','summarysizes','--map','--xref','--callgraph','--symbols','--info','sizes,totals,unused,veneers','--list',listing/'Lab7_SerialWeb.map','-o',axf,*objs])
  run([tool/'fromelf.exe','--i32combined','--output',objects/'Lab7_SerialWeb.hex',axf])
  log.write('BUILD SUCCEEDED: all compiler/linker/fromelf processes returned 0.\n')
 print('BUILD SUCCEEDED:',objects/'Lab7_SerialWeb.hex')

if __name__=='__main__':main()
