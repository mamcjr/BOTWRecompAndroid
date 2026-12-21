#!/usr/bin/env python3
"""Regression checks for async Vulkan request-ID reservation serialization."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "runtime/nvn/vulkan/async.c").read_text(encoding="utf-8")


def function_body(signature: str) -> str:
    start = source.find(signature)
    if start < 0:
        raise AssertionError(f"missing function: {signature}")
    opening = source.find("{", start)
    if opening < 0:
        raise AssertionError(f"missing body: {signature}")
    depth = 0
    for pos in range(opening, len(source)):
        if source[pos] == "{":
            depth += 1
        elif source[pos] == "}":
            depth -= 1
            if depth == 0:
                return source[opening + 1:pos]
    raise AssertionError(f"unterminated body: {signature}")


push = function_body("static uint64_t push(")
execute = function_body("void vk_async_execute(uint64_t handle)")
present = function_body("void vk_async_present(NvnTexture *t)")
call = function_body("void vk_async_call(void (*fn)(void *), void *arg)")
fence = function_body("uint64_t vk_async_fence(uint64_t guest_sync)")

checks = {
    "push owns q_lock while incrementing q_tail":
        "pthread_mutex_lock(&q_lock);" in push and "uint64_t id = ++q_tail;" in push,
    "execute serializes producers before reading q_tail":
        execute.index("pthread_mutex_lock(&p_lock);") < execute.index("uint64_t next = q_tail + 1;"),
    "execute reserves ID without taking q_lock":
        "pthread_mutex_lock(&q_lock);" not in execute[:execute.index("uint64_t next = q_tail + 1;")],
    "execute keeps p_lock through queue publication":
        execute.index("pthread_mutex_unlock(&p_lock);") > execute.index("push(REQ_EXEC"),
    "present serializes its push":
        present.index("pthread_mutex_lock(&p_lock);") < present.index("push(REQ_PRESENT") < present.index("pthread_mutex_unlock(&p_lock);"),
    "call serializes its push":
        "pthread_mutex_lock(&p_lock);" in call and "push(REQ_CALL" in call and "pthread_mutex_unlock(&p_lock);" in call,
    "fence serializes its push":
        fence.index("pthread_mutex_lock(&p_lock);") < fence.index("push(REQ_FENCE") < fence.index("pthread_mutex_unlock(&p_lock);"),
}

for name, ok in checks.items():
    print(("PASS" if ok else "FAIL") + ": " + name)
if not all(checks.values()):
    raise SystemExit(1)
print(f"{len(checks)}/{len(checks)} async queue ID lock checks passed")
