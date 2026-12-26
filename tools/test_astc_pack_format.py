#!/usr/bin/env python3
import os, re, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
h = open(os.path.join(ROOT, "runtime/nvn/vulkan/astc_pack.h"), encoding="utf-8").read()
assert 'sizeof(AstcPackSlot) == 56' in h, "AstcPackSlot must be 56 bytes"
assert 'sizeof(AstcPackFooter) == 208' in h, "AstcPackFooter must be 208 bytes"
lic = open(os.path.join(ROOT, "third_party/lz4/LICENSE"), encoding="utf-8").read()
assert "BSD" in lic or "Redistribution and use in source and binary forms" in lic
print("test_astc_pack_format.py: ALL PASSED")
