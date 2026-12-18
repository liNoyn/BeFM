from pathlib import Path
from zipfile import ZipFile,ZIP_DEFLATED
import hashlib,re,json,os
root=Path(__file__).resolve().parents[1]
os.chdir(root)
out=Path('build/packages')
out.mkdir(exist_ok=True)
for side in ['server','client','relay']:
 pkg=out/f'BeFM-{side}.zip'
 base='BeFM/' if side!='relay' else 'BeFM-Relay/'
 with ZipFile(pkg,'w',ZIP_DEFLATED,compresslevel=9) as z:
  if side=='relay':
   z.write('dist/relay/BeFM-Relay.exe',base+'BeFM-Relay.exe')
  else:
   with ZipFile('dist/'+pkg.name) as src:
    for i in src.namelist():
     if i.endswith('/') or '/notices/' in i or i in {base+'LICENSE',base+'LICENSE.md',base+'COPYING.md',base+'THIRD_PARTY_NOTICES.md'}: continue
     assert i.startswith(base) and '..' not in i and i.endswith(('.dll','.exe','.json','.png','.lang','.txt')),i
     assert 'config/' not in i and 'include/' not in i
     z.writestr(i,src.read(i))
  for f in [root/'LICENSE.md',root/'COPYING.md',root/'THIRD_PARTY_NOTICES.md',*sorted((root/'notices').glob('*'))]:
   z.write(f,base+f.relative_to(root).as_posix())
 with ZipFile(pkg) as z:
  assert z.testzip() is None
  for i in z.namelist():
   b=z.read(i)
   assert not re.search(rb'(?i)[a-z]:[\\/]users[\\/]|\.pdb\b|[\\/]AppData[\\/]',b.replace(b'\0',b'')),i
   if i.endswith('manifest.json'):assert json.loads(b)['version']=='0.1.0'
  print(pkg.name,len(z.namelist()),pkg.stat().st_size)
  if side=='client':assert z.read('BeFM/OpenAL32.dll') and z.read('BeFM/BeFM-Capture.exe')
  if side!='relay':assert z.read('BeFM/BeFM.dll')
archive = Path('dist/openal-soft-1.24.3.tar.gz')
if not archive.exists():
 from urllib.request import urlopen
 with urlopen('https://github.com/kcat/openal-soft/archive/refs/tags/1.24.3.tar.gz',timeout=60) as src:
  data=src.read()
else:
 data=archive.read_bytes()
if hashlib.sha256(data).hexdigest() != '7e1fecdeb45e7f78722b776c5cf30bd33934b961d7fd2a11e0494e064cc631ce':
 raise ValueError('OpenAL Soft source checksum mismatch')
(out/archive.name).write_bytes(data)
assets=sorted([*out.glob('*.zip'),*out.glob('*.tar.gz')])
assert len(assets)==4
(out/'SHA256SUMS.txt').write_bytes(''.join(hashlib.sha256(f.read_bytes()).hexdigest()+'  '+f.name+'\n' for f in assets).encode())
