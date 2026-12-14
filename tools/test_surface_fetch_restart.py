#!/usr/bin/env python3
"""
Host regression test for nitro-perf v18 fixes:
1. 4-corner window artifact fix: linear IOSurface / buffer-backed colour attachments
   set nvk_image.linear + _surfColMask and trigger nvmtlSurfaceFetchRestart (end + resume
   with LOAD_OP_LOAD) before framebuffer-fetch draws reading those colour attachments.
2. Sleep/wake spike fixes:
   - NVRMFB separates fGpuSlept (cleared immediately on NVRMGpuPower(1)) from fSysSlept
     and gates vramGrant on fGpuSlept instead of fSysSlept.
   - NVRMFB vramPoolDrainOffGate releases NVRMDisplayGate before calling vramFreeDoItem
     and vramGrant runs partial targeted off-gate drain before falling back to full drain.
   - NVRM nvrm_power_resume arms NVRM_TGP_RESUME_MS (250 ms) instead of 2000 ms.
   - NVRM os_lock_user_pages rate-limits prepare failure kprintf while keeping kIODirectionInOut.
   - nvmtl-boost detects S3 sleep via mach_continuous_time - mach_absolute_time and re-applies boost.
3. WindowServer Mission Control latency fixes:
   - install-nitro-perf.sh configures NVRM_EVENT_WAIT_SPIN_US=48 (not 120).
   - NVMTLEventSync uses os_unfair_lock g_ws_holds_lock + inline holds IDs instead of @synchronized/NSCountedSet.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
fails = 0


def check(name: str, ok: bool, detail: str = "") -> None:
    global fails
    print(f"{'ok  ' if ok else 'FAIL'} {name}" + (f": {detail}" if detail and not ok else ""))
    if not ok:
        fails += 1


def main() -> int:
    vk_h = (ROOT / "plugin/nvmtl_vk.h").read_text()
    vk_c = (ROOT / "plugin/nvmtl_vk.c").read_text()
    obj_h = (ROOT / "plugin/NVMTLObjects.h").read_text()
    obj_m = (ROOT / "plugin/NVMTLObjects.m").read_text()
    ev_m = (ROOT / "plugin/NVMTLEventSync.m").read_text()
    fb_cpp = (ROOT / "kexts/NVRMFB/fb/nvrm-fb.cpp").read_text()
    pwr_cpp = (ROOT / "kexts/NVRM/nvrm_power.cpp").read_text()
    osx2_cpp = (ROOT / "kexts/NVRM/os-xnu2.cpp").read_text()
    boost_c = (ROOT / "tools/nvmtl-boost/nvmtl_boost.c").read_text()
    inst_sh = (ROOT / "package/install-nitro-perf.sh").read_text()

    # 1. 4-corner linear surface fetch restart
    check("nvk_image carries linear flag", "uint8_t linear;" in vk_h)
    check("buffer-alias linear images set out->linear = 1", "out->linear = 1;" in vk_c)
    check("NVMTLRenderCommandEncoder declares _surfColMask", "uint32_t _surfColMask;" in obj_h)

    m_build = re.search(r"- \(BOOL\)nvmtlBuildPass:\(MTLRenderPassDescriptor \*\)d \{(.*?)\n\}", obj_m, re.S)
    build_body = m_build.group(1) if m_build else ""
    check("nvmtlBuildPass resets and populates _surfColMask for linear/vram/backBuf attachments",
          "_surfColMask = 0;" in build_body and "[t nvi]->linear" in build_body and "_surfColMask |= 1u << i;" in build_body)

    m_restart = re.search(r"- \(BOOL\)nvmtlSurfaceFetchRestart \{(.*?)\n\}", obj_m, re.S)
    restart_body = m_restart.group(1) if m_restart else ""
    check("nvmtlSurfaceFetchRestart ends render pass and resumes with LOAD_OP_LOAD",
          "nvmtl_vk_cmd_end_render" in restart_body and
          "_pass.load |= keep;" in restart_body and
          "[self setRenderPipelineState:resume];" in restart_body)

    m_bind = re.search(r"- \(BOOL\)nvmtlBindSamplerPipeline \{(.*?)\n\}", obj_m, re.S)
    bind_body = m_bind.group(1) if m_bind else ""
    check("nvmtlBindSamplerPipeline triggers nvmtlSurfaceFetchRestart for unshadowed linear fetch or self-sample",
          "(activeFetch | _selfSampleColMask) & _surfColMask" in bind_body and
          "![self nvmtlSurfaceFetchRestart]" in bind_body and
          "nvmtl_vk_cmd_self_sample_barrier" in bind_body)
    check("nvmtl_check_self_sample redirects self-sampled shadowed linear attachment to active optimal shadow",
          "nvmtl_check_self_sample(" in obj_m and
          "orig == enc->_linOrigCol[c]" in obj_m and
          "*ioView = enc->_pass.colview[c];" in obj_m)
    check("nvmtl_vk.c filters dead [[color(n)]] reads via nvmtl_spirv_live_fetch_mask",
          "nvmtl_spirv_live_fetch_mask(" in vk_c and
          "p->fetch_mask & c->pass_col_mask" in vk_c)

    # 2. Sleep/wake fixes in NVRMFB, NVRM, and nvmtl-boost
    m_grant = re.search(r"bool NVRMNVDAFramebuffer::vramGrant\(struct NVRMVramRequest \*r\)\n\{(.*?)\n\}", fb_cpp, re.S)
    grant_body = m_grant.group(1) if m_grant else ""
    check("vramGrant checks fGpuSlept and never refuses on fSysSlept",
          "fGpuSlept" in grant_body and "fSysSlept" not in grant_body)
    check("vramGrant uses off-gate partial targeted drain before full drain",
          "nvrmVramPoolDrainTarget(" in grant_body and "vramPoolDrainOffGate(" in grant_body)

    m_drain = re.search(r"bool NVRMNVDAFramebuffer::vramPoolDrainOffGate\([^)]*\)\n\{(.*?)\n\}", fb_cpp, re.S)
    drain_body = m_drain.group(1) if m_drain else ""
    check("vramPoolDrainOffGate tracks gVramDirectInFlight under gate and frees off-gate",
          "NVRMDisplayGate dg;" in drain_body and
          "gVramDirectInFlight++" in drain_body and
          "vramFreeDoItem(it);" in drain_body)

    m_pwr = re.search(r'if \(functionName && functionName->isEqualTo\("NVRMGpuPower"\)\)(.*?)return kIOReturnSuccess;', fb_cpp, re.S)
    pwr_body = m_pwr.group(1) if m_pwr else ""
    check("NVRMGpuPower sets fGpuSlept=1 on standby/lost and clears fGpuSlept=0 immediately on resume",
          "__atomic_store_n(&fGpuSlept, 1" in pwr_body and
          "__atomic_store_n(&fGpuSlept, 0" in pwr_body)

    check("nvrm_power_resume uses fast 250ms NVRM_TGP_RESUME_MS",
          "#define NVRM_TGP_RESUME_MS 250u" in pwr_cpp and
          "nvrm_tgp_arm(NVRM_TGP_RESUME_MS);" in pwr_cpp)

    m_upin = re.search(r"os_lock_user_pages\([^)]*\)\n\{(.*?)\n\}", osx2_cpp, re.S)
    upin_body = m_upin.group(1) if m_upin else ""
    check("os_lock_user_pages keeps kIODirectionInOut for write pins and rate-limits prepare failures",
          "write ? kIODirectionInOut : kIODirectionOut" in upin_body and
          "(f <= 4 || (f & 0xFF) == 0)" in upin_body)

    check("nvmtl-boost detects S3 sleep via mach_continuous_time - mach_absolute_time",
          "mach_continuous_time()" in boost_c and
          "mach_absolute_time()" in boost_c and
          "boost_sleep_occurred(" in boost_c)

    # 3. Mission Control & WindowServer CPU optimizations
    check("install-nitro-perf.sh sets NVRM_EVENT_WAIT_SPIN_US=48 and installs nvmtl-boost",
          "NVRM_EVENT_WAIT_SPIN_US=48" in inst_sh and
          "NVRM_EVENT_WAIT_SPIN_US=120" not in inst_sh and
          "nvmtl-boost" in inst_sh)
    check("NVMTLEventSync replaces @synchronized(nvmtl_ws_lock()) + NSCountedSet with os_unfair_lock + flat C table",
          "static os_unfair_lock g_ws_holds_lock = OS_UNFAIR_LOCK_INIT;" in ev_m and
          "[NSCountedSet" not in ev_m and
          "static NSCountedSet" not in ev_m and
          "nvmtl_ws_lock()" not in ev_m)

    if fails:
        print(f"FAILED ({fails})")
        return 1
    print("PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
