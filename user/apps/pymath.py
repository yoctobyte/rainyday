# apps-check python32 (0200): random's constants one at a time, each result's bits, information
import math, struct
for name, v in (("exp", -0.5), ("sqrt", 2.0), ("log", 4.0), ("log", 4.5)):
    try:
        r = getattr(math, name)(v)
        print("pymath:", name, v, r, struct.pack("<d", r).hex())
    except Exception as e:
        print("pymath:", name, v, "raised", e)
print("pymath: float", float("-0.5"), struct.pack("<d", -0.5).hex(), 4 * 0.6, 1.0 / 3.0)
