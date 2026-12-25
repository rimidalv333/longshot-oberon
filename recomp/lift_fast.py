"""(LF1, hookshot) The game-code translation speed-ups ported from Longshot (HeyListen triage #1), behind one lift-time switch.

  GAME_LIFT_FAST=1   (lift time, off unless set: the defaults change only after a console run confirms them)
    - registers and flags as C locals (Longshot #1576, recomp/guest_locals.py): A64_LOCAL_REGS (6), A64_LOCAL_FLAGS (1),
      only in the functions play was seen to run (recomp/ran_funcs.txt; A64_LOCAL_FUNCS=all: every function)
    - TBL/EXT, vector loads/moves, DUP and FMUL by element as single vector instructions (#1576, recomp/fastvec.py):
      A64_NO_VBYTES / A64_NO_VMOVES / A64_NO_VFPX_ELEM turn each off (any value)
    - SSE fast paths for the lane-by-lane float forms (#1782, recomp/vecfp.py): A64_VECFP (1, 0, or a list of groups)
    - fast float regions over guest stores and vector moves (#1880, recomp/fastfp.py): A64_FASTFP_STORES, A64_FASTFP_VMOVES
    - NaN/infinite operands and exact-zero multiply-adds kept off the software bodies (#1905, recomp/fpxkeep.py): A64_FPXKEEP
    - a subtraction's V flag as N xor (a < b) (#1871, recomp/cmpflags.py): A64_SUB_V
    - (hookshot, TURBO6) the page marks shared in functions with locals too (recomp/guest_locals.py mark_groups): A64_MARK_LOCALS; the
      results of scalar float ops, lane moves and 16-byte logic kept in vector registers (recomp/scalarfp.py): A64_SCALAR_FP
  Unset (or 0): each of these is set to its off value here unless it is already set, so the lift writes what it wrote
  before the port (each pass's own switch still wins when it is set). The A64_* values and GAME_LIFT_FAST are in build.sh's
  lift key: changing them translates the game again.

Not taken from Longshot: the relink's A64_LOCAL_VREGS with these (an untested pairing: recomp/guest_locals.py keeps every
spliced function in the context then)."""
import os

# (the off value of each pass's switch: what the lift wrote before LF1)
OFF = (
    ("A64_LOCAL_REGS", "0"),
    ("A64_LOCAL_FLAGS", "0"),
    ("A64_NO_VBYTES", "1"),
    ("A64_NO_VMOVES", "1"),
    ("A64_NO_VFPX_ELEM", "1"),
    ("A64_VECFP", "0"),
    ("A64_FASTFP_STORES", "0"),
    ("A64_FASTFP_VMOVES", "0"),
    ("A64_FPXKEEP", "0"),
    ("A64_SUB_V", "0"),
    ("A64_SCALAR_FP", "0"),
)


def on():
    return os.environ.get("GAME_LIFT_FAST", "").strip().lower() not in ("", "0", "false", "off", "no")


def defaults():
    """Before the passes are imported or installed: with GAME_LIFT_FAST off, each pass's switch at its off value unless set"""
    if not on():
        for name, value in OFF:
            os.environ.setdefault(name, value)


def fastvec_wanted():
    """recomp/fastvec.py installed only when one of its three parts is on: its install also puts its helpers in a64_fpx.h and
    replaces the kit's a64_vfpx_mul32, so with all three off the header stays what it was before LF1"""
    e = os.environ.get
    return not (e("A64_NO_VBYTES") and e("A64_NO_VMOVES") and (e("A64_NO_VFPX") or e("A64_NO_VFPX_ELEM")))


def summary():
    """One line for the lift's log: which passes are on"""
    import a64_lift
    e = os.environ.get
    parts = [
        "locals %s regs%s" % (a64_lift.local_regs(), " + flags" if a64_lift.local_flags() else ""),
        "vbytes %s" % ("off" if e("A64_NO_VBYTES") else "on"),
        "vmoves %s" % ("off" if e("A64_NO_VMOVES") else "on"),
        "vfpx_elem %s" % ("off" if (e("A64_NO_VFPX") or e("A64_NO_VFPX_ELEM")) else "on"),
        "vecfp %s" % e("A64_VECFP", "1"),
        "fastfp stores %s vmoves %s" % (e("A64_FASTFP_STORES", "1"), e("A64_FASTFP_VMOVES", "1")),
        "fpxkeep %s" % e("A64_FPXKEEP", "1"),
        "sub_v %s" % e("A64_SUB_V", "1"),
        "scalar fp %s" % e("A64_SCALAR_FP", "1"),
    ]
    return "lift fast (GAME_LIFT_FAST=%s): %s" % ("1" if on() else "0", ", ".join(parts))
