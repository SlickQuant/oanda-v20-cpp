"""Build pinned SlickQuant dependencies against an existing vcpkg installation.

Example: python tools/bootstrap_dependencies.py --vcpkg D:/repo/vcpkg
An existing checkout is reused if it sits at the pinned commit; nothing is reset or overwritten.
"""
import argparse
from pathlib import Path
import subprocess

ROOT=Path(__file__).resolve().parents[1]
DEPENDENCIES=[('slick-shm','v0.1.7'),('slick-queue','v2.5.0'),('slick-stream-buffer','v2.1.1'),
              ('slick-stream-buffer-multiplexer','v2.2.1'),('slick-dynamic-buffer','v1.0.2'),('slick-net','v4.3.0')]
def run(args,**kw): subprocess.run([str(a) for a in args],check=True,**kw)
def main():
    p=argparse.ArgumentParser();p.add_argument('--vcpkg',required=True,type=Path);p.add_argument('--work',type=Path,default=ROOT/'out/dependencies')
    p.add_argument('--config',default='Release',choices=['Debug','Release']);p.add_argument('--triplet',required=True);a=p.parse_args()
    work=a.work.resolve();work.mkdir(parents=True,exist_ok=True);prefix=work/'install'
    for name,rev in DEPENDENCIES:
        source=work/name
        if not source.exists():
            run(['git','clone','https://github.com/SlickQuant/'+name+'.git',source]);run(['git','-C',source,'checkout',rev])
        actual=subprocess.check_output(['git','-C',source,'rev-parse','HEAD'],text=True).strip()
        expected=subprocess.check_output(['git','-C',source,'rev-parse',rev+'^{commit}'],text=True).strip()
        if actual!=expected: raise SystemExit(f'{source} is not at {rev}; use a separate --work directory')
        build=work/(name+'-build')
        run(['cmake','-S',source,'-B',build,f'-DCMAKE_BUILD_TYPE={a.config}',f'-DCMAKE_CONFIGURATION_TYPES={a.config}',f'-DCMAKE_INSTALL_PREFIX={prefix}',
             f'-DCMAKE_PREFIX_PATH={prefix}',f'-DCMAKE_TOOLCHAIN_FILE={a.vcpkg.resolve()}/scripts/buildsystems/vcpkg.cmake',
             f'-DVCPKG_TARGET_TRIPLET={a.triplet}','-DSLICK_SHM_BUILD_TESTS=OFF','-DSLICK_SHM_BUILD_EXAMPLES=OFF',
             '-DBUILD_SLICK_QUEUE_TESTS=OFF','-DBUILD_SLICK_STREAM_BUFFER_TESTS=OFF',
             '-DBUILD_SLICK_STREAM_BUFFER_MULTIPLEXER_TESTS=OFF','-DBUILD_SLICK_DYNAMIC_BUFFER_TESTS=OFF',
             '-DBUILD_SLICK_NET_TESTS=OFF','-DBUILD_SLICK_NET_EXAMPLES=OFF'])
        run(['cmake','--build',build,'--config',a.config,'--parallel','2'])
        run(['cmake','--install',build,'--config',a.config])
    print('Dependencies installed:',prefix)
if __name__=='__main__': main()
