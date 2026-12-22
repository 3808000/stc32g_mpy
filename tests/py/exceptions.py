# try/except/else/finally, raise and assert regression

try:
    raise "boom"
except:
    print("catchall", "ok")

try:
    raise ValueError("bad")
except ValueError as e:
    print("value", e)

try:
    raise TypeError("type")
except ValueError:
    print("wrong")
except (TypeError, KeyError) as e:
    print("tuple", e)

try:
    1 / 0
except ZeroDivisionError as e:
    print("zero", e)

try:
    missing
except NameError as e:
    print("name", e)

try:
    [1][3]
except IndexError as e:
    print("index", e)

try:
    {"a": 1}["b"]
except KeyError as e:
    print("key", e)

try:
    1 + "x"
except TypeError as e:
    print("type", e)

try:
    1 / 0
except Exception as e:
    print("generic", e)

try:
    print("normal")
except:
    print("bad")
else:
    print("else")

try:
    raise "x"
except:
    print("caught")
else:
    print("bad")

try:
    print("fin-body")
finally:
    print("fin")

for i in range(3):
    try:
        if i == 1:
            break
        print("loop", i)
    finally:
        print("loop-fin", i)

def f():
    try:
        return 7
    finally:
        print("ret-fin")

print("ret", f())

def deep():
    raise ValueError("deep")

try:
    deep()
except ValueError as e:
    print("prop", e)

try:
    try:
        raise ValueError("re")
    except ValueError:
        raise
except ValueError as e:
    print("reraise", e)

try:
    assert True
    assert False, "assert msg"
except AssertionError as e:
    print("assert", e)

try:
    try:
        raise "first"
    finally:
        raise "second"
except RuntimeError as e:
    print("override", e)