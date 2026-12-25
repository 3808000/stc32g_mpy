# Repeated file, bound method, bytes and directory allocations must be released.
import os, gc
with open('mem', 'wb') as f:
    f.write(b'abc')
del f

def cycle():
    with open('mem', 'rb') as f:
        read = f.read
        assert read(3) == b'abc'
    os.ilistdir('/')

# Warm up both the loop and its globals before comparing equal workloads.
before = 0
after = 0
for i in range(10):
    cycle()
before = gc.mem_free()
for i in range(1000):
    cycle()
after = gc.mem_free()
print('stable heap', after == before)
