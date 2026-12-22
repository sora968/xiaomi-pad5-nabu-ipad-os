"""Firmware-free host checks; no USB, boot, deployment or network actions."""
from pathlib import Path
import argparse,ast,json,os,shutil,subprocess,sys,time
ROOT=Path(__file__).resolve().parents[1];NATIVE=ROOT/'experiments/hakios'
def main():
 parser=argparse.ArgumentParser();parser.add_argument('--sanitize',action='store_true');args=parser.parse_args()
 out=ROOT/'build/public-host'/('sanitized' if args.sanitize else 'release');out.mkdir(parents=True,exist_ok=True)
 os.environ['PYTHONDONTWRITEBYTECODE']='1';os.environ['TMPDIR']=str(out);os.environ['TMP']=str(out);os.environ['TEMP']=str(out)
 compiler=next((shutil.which(n) for n in ['clang++-18','clang++','g++','c++'] if shutil.which(n)),None)
 if not compiler:raise RuntimeError('A C++17 compiler is required')
 results=[]
 def run(name,cmd,env=None):
  started=time.monotonic();p=subprocess.run(cmd,cwd=ROOT,capture_output=True,env=env,timeout=180)
  (out/(name+'.log')).write_bytes(p.stdout+p.stderr);results.append(dict(name=name,exit=p.returncode,seconds=round(time.monotonic()-started,3)))
  (out/'report.json').write_text(json.dumps(dict(results=results),indent=2)+'\n')
  print(name,'PASS' if not p.returncode else 'FAIL',flush=True)
  if p.returncode:print((p.stdout+p.stderr).decode(errors='replace')[-5000:]);raise RuntimeError(name)
 run('publication-audit',[sys.executable,'-B',str(ROOT/'scripts/audit_public_tree.py')])
 # Parse source without importing build/deployment scripts.
 syntax=[]
 for base in ['scripts','tools','research/installer-r3']:
  for p in (ROOT/base).rglob('*.py'):ast.parse(p.read_text(encoding='utf-8-sig'),filename=str(p));syntax.append(p.relative_to(ROOT).as_posix())
 (out/'syntax.json').write_text(json.dumps(dict(python_files=len(syntax)),indent=2)+'\n')
 flags=['-std=c++17','-pthread','-Wall','-Wextra','-Werror']+(['-O1','-g','-fsanitize=address,undefined','-fno-sanitize-recover=all','-fno-omit-frame-pointer'] if args.sanitize else ['-O2'])
 for name,source,includes in [
  ('all-use-tracker',NATIVE/'tests/tracker_reason_test.cpp',[]),
  ('quad-classifier',NATIVE/'experiments/geometry/quad_class_test.cpp',[NATIVE/'src',NATIVE/'experiments/geometry']),
  ('geometry-control',ROOT/'scripts/tests/geometry_control.cpp',[NATIVE/'experiments/geometry']),
  ('kernel-backing-cache',ROOT/'patches/nabu-gpu/tests/kernel_backing_cache_test.cpp',[ROOT/'patches/nabu-gpu']),
  ('gpu-power-policy',ROOT/'patches/nabu-gpu/tests/gpu_power_policy_test.cpp',[ROOT/'patches/nabu-gpu']),
  ('scheduler-priority',ROOT/'patches/nabu-gpu/tests/scheduler_priority_test.cpp',[]),
  ('dpu-vblank-sleep',ROOT/'patches/nabu-display/tests/dpu_vblank_sleep_test.cpp',[ROOT/'patches/nabu-display']),
  ('adreno-lrz-policy',NATIVE/'tests/lrz_test.cpp',[NATIVE/'include']),
  ('cpu-freq-policy',ROOT/'patches/nabu-power/NabuCpuFreqTest.cpp',[ROOT/'patches/nabu-power'])]:
  exe=out/(name+('.exe' if os.name=='nt' else ''))
  run(name+'-compile',[compiler,*flags,*['-I'+str(p) for p in includes],str(source),'-o',str(exe)])
  run(name,[str(exe)])
 c_compiler=next((shutil.which(n) for n in ['clang-18','clang','gcc','cc'] if shutil.which(n)),None)
 if c_compiler:
  c_flags=['-std=c11','-Wall','-Wextra','-Werror']+(['-O1','-g','-fsanitize=address,undefined','-fno-sanitize-recover=all','-fno-omit-frame-pointer'] if args.sanitize else ['-O2'])
  exe=out/('common-auth-policy'+('.exe' if os.name=='nt' else ''))
  run('common-auth-policy-compile',[c_compiler,*c_flags,str(ROOT/'userland/common-mainline/tests/test_nabu_common_auth_policy.c'),'-o',str(exe)])
  run('common-auth-policy',[str(exe)])
 env=os.environ.copy();installer=ROOT/'research/installer-r3';env['PYTHONPATH']=os.pathsep.join(str(installer/p) for p in ['installer','tools','tests'])
 run('adb-bytes',[sys.executable,'-B','-m','unittest','discover','-s',str(installer/'tests'),'-p','test_adb_bytes.py','-v'],env)
 result=dict(passed=True,hardware_tested=False,network_used=False,python_files=len(syntax),sanitize=args.sanitize,results=results)
 (out/'report.json').write_text(json.dumps(result,indent=2)+'\n');print(json.dumps(result),flush=True)
if __name__=='__main__':main()
