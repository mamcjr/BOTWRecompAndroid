#!/usr/bin/env python3
"""Host structural verification for S13 shader_cache.pack, PipeManifest, romfs precompiler, and 11-locale i18n."""
import os
import re

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))

REQUIRED_I18N_KEYS = [
    "Preparing shaders",
    "Scanning shader archives...",
    "Compiling core shaders...",
    "Compiling effect shaders...",
    "Warming graphics pipelines...",
    "Shaders:",
    "Pipelines:",
    "Skip / Run in Background",
]

LOCALES = ["de", "es", "fr", "it", "ja", "ko", "nl", "pt", "ru", "zh_hans", "zh_hant"]


def check_i18n():
    for loc in LOCALES:
        p = os.path.join(ROOT, "runtime", "ui", f"i18n_{loc}.inc")
        assert os.path.isfile(p), f"Missing locale file: {p}"
        txt = open(p, "r", encoding="utf-8").read()
        for key in REQUIRED_I18N_KEYS:
            needle = f'"{key}"'
            assert needle in txt, f"Missing i18n key {needle} in i18n_{loc}.inc"
            idx = txt.index(needle)
            snippet = txt[idx : idx + 220]
            assert not re.search(r"#\d{2,4}", snippet), f"Issue ref found in {loc}: {snippet}"
    print(f"[OK] All {len(LOCALES)} i18n_*.inc locales contain all {len(REQUIRED_I18N_KEYS)} precompile keys")


def check_headers_and_guards():
    checks = [
        ("runtime/nvn/vulkan/shader_pack.h", "sizeof(ShaderPackFileHdr) == 64", "sizeof(ShaderPackRecHdr) == 48"),
        ("runtime/nvn/vulkan/pipe_manifest.h", "sizeof(PipeManifestHdr) == 80", "PIPE_MANIFEST_MAX_CAP"),
        ("runtime/nvn/vulkan/romfs_precompile.h", "sizeof(PrecompileState) == 64", "PRECOMPILE_STAGE_EFFECT_SHADERS"),
        ("runtime/nvn/vulkan/watchdog.h", "WD_R_PACK_IO", "WD_R_BUILD_WAIT"),
        ("runtime/nvn/vulkan/exec.c", "LARECOMP_WARM_BURST_US", "vk_exec_precompile_pipe_batch"),
        ("runtime/nvn/maxwell/translate.c", "static __thread char bufs", "maxwell_precheck_supported"),
    ]
    for rel, tok1, tok2 in checks:
        p = os.path.join(ROOT, rel)
        txt = open(p, "r", encoding="utf-8").read()
        assert tok1 in txt, f"{rel} missing {tok1}"
        assert tok2 in txt, f"{rel} missing {tok2}"
    print("[OK] All S13 shader pack / precompile struct assertions and thread-safety guards verified")


def main():
    check_i18n()
    check_headers_and_guards()
    print("test_s13_pack_format: ALL PASSED")


if __name__ == "__main__":
    main()
