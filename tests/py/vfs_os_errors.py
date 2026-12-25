# VFS os error paths regression

import fs
print("mount", fs.mount())
import os

os.mkdir("dir1")
os.mkdir("dir1/sub")
with open("/dir1/sub/f.txt", "w") as f:
    f.write("nested")
with open("/top.txt", "w") as f:
    f.write("top")

try:
    os.mkdir("dir1")
except OSError as e:
    print("mkdir_exists", e.errno)
try:
    os.mkdir("no_parent/child")
except OSError as e:
    print("mkdir_parent", e.errno)
try:
    os.chdir("no_such_dir")
except OSError as e:
    print("chdir_missing", e.errno)
try:
    os.chdir("top.txt")
except OSError as e:
    print("chdir_file", e.errno)
try:
    os.rmdir("/dir1")
except OSError as e:
    print("rmdir_nonempty", e.errno)
try:
    os.rmdir("/top.txt")
except OSError as e:
    print("rmdir_file", e.errno)
try:
    os.rmdir("no_such_dir")
except OSError as e:
    print("rmdir_missing", e.errno)
try:
    open("/dir1")
except OSError as e:
    print("open_dir", e.errno)
try:
    os.remove("/dir1")
except OSError as e:
    print("remove_dir", e.errno)
try:
    os.stat("missing")
except OSError as e:
    print("stat_missing", e.errno)
    try:
        raise e
    except IOError as saved:
        assert saved.errno == 2 and saved.args[0] == 2
try:
    raise OSError('2 files missing')
except OSError as e:
    assert e.errno is None and e.args[0] == '2 files missing'
try:
    raise OSError()
except OSError as e:
    assert len(e.args) == 0 and repr(e) == 'OSError()'
try:
    os.remove('top.txt', 'extra')
    assert False
except TypeError:
    assert os.stat('top.txt')[6] == 3
fs.write('legacy/', 'keep')
try:
    os.rmdir('legacy')
    assert False
except OSError:
    assert fs.read('legacy/') == 'keep'
