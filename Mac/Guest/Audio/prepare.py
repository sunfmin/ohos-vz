"""Build an optional audio vendor image alongside the other local Mac products."""
import hashlib
import mmap
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

source = Path(__file__).resolve()
mac = source.parents[2]
stock = mac.parent / 'build/oniro/img/images/vendor.img'
sdk = Path(sys.argv[1])
output = mac / '.build/vendor-audio.img'
output.parent.mkdir(parents=True, exist_ok=True)

# These two contiguous ext4 extents hold the arm64 HDI adapters in Oniro v7.0.5.
# Never use this layout or the matching struct offsets on another image.
expected = 'b80460d6b4054848df623e4fa82ee37a1560e89cb9aa9aaf02fd848f739ce5c2'
with tempfile.TemporaryDirectory(dir=output.parent) as folder:
    copy = Path(folder) / output.name
    shutil.copyfile(stock, copy)
    with copy.open('r+b') as f, mmap.mmap(f.fileno(), 0) as image:
        if hashlib.sha256(image).hexdigest() != expected:
            sys.exit('Unknown vendor image. Verify the HDI layout before enabling audio.')
        for role, offset, size in [('render', 149155840, 82456), ('capture', 148537344, 79896)]:
            name = f'libaudio_{role}_adapter.z.so'
            library = copy.parent / name
            subprocess.run([sdk / 'llvm/bin/clang', '--target=aarch64-linux-ohos',
                            '--sysroot=' + str(sdk / 'sysroot'), '-std=c11', '-D_GNU_SOURCE',
                            '-Wall', '-Wextra', '-Werror', '-O2', '-fPIC', '-shared',
                            '-Wl,-z,defs,-soname,' + name, source.with_name('adapter.c'),
                            '-o', library], check=True)
            data = library.read_bytes()
            if len(data) > size or image[offset:offset + 4] != b'\x7fELF':
                sys.exit(f'Adapter does not fit the original extent: {role}')
            image[offset:offset + size] = data.ljust(size, b'\0')
    copy.replace(output)
print(output)
