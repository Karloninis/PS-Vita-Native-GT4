quick() { echo "const s32 n = e & 1u ? 0 : ps2::$1(); n && (BUDGET -= n, true)"; }
lock() { echo "const s32 n = e & 1u ? 0 : ps2::$1(); ({ if (n < 0) [[unlikely]] { STN(CPU.r[31].w, e); return UNWIND(0x$2u); } }), n && (BUDGET -= n, true)"; }
native() { echo "const s32 n = e & 1u ? 0 : $1(e); n && (BUDGET -= n, true)"; }
steps() { echo "u32 s; STN(CPU.r[29].w, SP); PS2_EE_SYNC(s = ps2::beside::$1()); SETSP(LDL(CPU.r[29].w)); if (s == ps2::beside::kGoOnWithIt) return UNWIND(CPU.pc);" \
  "if (s == ps2::beside::kWaitSent) { if (f_00107840($2)) return 1; continue; } if (s == ps2::beside::kLetGo) { if (f_004A06F0($2)) return 1; continue; }" \
  "if (s == ps2::beside::kFrameEnd) { STL(CPU.r[4].w, LD32(RAM + 0x617D84)); if (f_00107878($2)) return 1; continue; }" \
  "if (s == ps2::beside::kFrameWait) { STL(CPU.r[4].w, ps2::beside::frame_wait()); if (f_004A22C0($2)) return 1; continue; }" \
  "if (s == ps2::beside::kHold) { if (f_004A0690($2)) return 1; continue; } if (s == ps2::beside::kBegin) { if (f_001077F8($2)) return 1; continue; }"; }
side() { echo "{ s32 n; STN(CPU.r[29].w, SP); PS2_EE_SYNC(n = ps2::side::cars($1, LDL(CPU.r[18].w), LDL(CPU.r[21].w), $2)); if (n < 0) [[unlikely]] { SETSP(LDL(CPU.r[29].w)); return UNWIND(CPU.pc); } if (n) { BUDGET -= n; $3 } }"; }
behind() { echo "if (ps2::side::g_unfinished) [[unlikely]] { STN(CPU.r[29].w, SP); PS2_EE_SYNC(ps2::side::go_on()); SETSP(LDL(CPU.r[29].w)); return UNWIND(CPU.pc); }"; }
HOOKS=(
  --inside 33C8E8 "ps2::side::g_elsewhere = ps2::side::sounds(r17, r21, LDL(CPU.r[22].w));"
  --inside 33C924 "if (ps2::side::g_elsewhere) { STN(CPU.r[3].w, r3); goto L_0033C93C; }"
  --inside 33C984 "if (ps2::side::g_elsewhere) goto S_0033C984;"
  --hook 576100 "!(e & 1u) && ps2::side::g_sounds && &CPU == &ps2::g_cpu && (PS2_EE_SYNC(ps2::side::join()), false)"
  --inside 34DE00 "$(side 0 "LDL(CPU.r[16].w)" "goto L_0034DFE8;")"
  --inside 34DFDC "$(behind)"
  --inside 34E0C8 "$(side 1 "LDL(CPU.r[16].w)" "r5 = 0; r16 = LDL(CPU.r[16].w); goto L_0034E1D8;")"
  --inside 34E1CC "$(behind)"
  --inside 34E878 "$(side 2 "LD32((HSP + 8))" "r5 = 0; goto L_0034E8B4;")"
  --inside 34E8A4 "$(behind)"
  --inside 101414 "for (;;) { $(steps before_picture 0x00101414u) if (s == ps2::beside::kAway) goto L_00101420; break; }"
  --inside 101790 "if (ps2::beside::g_away && LD32(RAM + 0x617D48)) for (;;) { $(steps before_change 0x00101790u) break; }"
  --hook 4A22C0 "!(e & 1u) && ps2::beside::g_no_wait && &CPU == &ps2::g_cpu && (CPU.r[2].sd[0] = 0, BUDGET -= 20, true)"
  --inside 101740 "if (ps2::beside::g_away) goto L_00101750;"
  --inside 101768 "if (ps2::beside::g_away) goto L_00101778;"
  --inside 10180C "if (ps2::beside::g_away) { STN(CPU.r[2].w, ps2::beside::frame_end_result()); goto L_00101818; }"
  --hook 33D970 "!(e & 1u) && ps2::leave_out_picture(CPU)"
  --hook 458290 "!(e & 1u) && (ps2::about_to_paint(CPU), false)"
  --hook 573898 "!(e & 1u) && (ps2::about_to_unpack(LDL(CPU.r[4].w)), false)"
  --inside 564050 "if (ipu::play_macroblocks(SP, LDL(CPU.r[22].w))) goto L_00564334;"
  --inside 563890 "ipu::skip_filler();"
  --inside 1FD8B8 "if (ipu::film::send(LDL(CPU.r[16].w), r4, 0, LD32((p16 + 148)))) goto L_001FD924;"
  --inside 1FD788 "if (ipu::film::send(LDL(CPU.r[16].w), LD32((p16 + 144)), r20, r21)) goto L_001FD814;"
  --inside 1FDA18 "if (ipu::film::send(LDL(CPU.r[17].w), LD32((p17 + 144)) / 2, r20, r21)) goto L_001FDAB8;"
  --hook 2771A8 "!(e & 1u) && &CPU == &ps2::g_cpu && ps2::ipu::film::still(LDL(CPU.r[4].w), LDL(CPU.r[5].w)) && (CPU.r[2].sd[0] = 0, BUDGET -= 4000, true)"
  --inside 1FDB60 "if (ipu::film::send_still(LDL(CPU.r[16].w))) goto L_001FDBCC;"
  --inside 4A126C "if (ps2::send_picture(r5, LD32((p17 + 4)))) goto L_004A1288;"
  --hook 5A4724 "$(quick quick_copy)"
  --hook 5A48D8 "$(quick quick_fill)"
  --hook 576418 "$(lock quick_lock 576418)"
  --hook 576640 "$(lock quick_unlock 576640)"
  --hook 576788 "$(lock quick_lock_plain 576788)"
  --hook 5767C0 "$(lock quick_unlock_plain 5767C0)"
  --hook 3B6FD0 "const s32 n = e & 1u ? 0 : ({ if (ps2::side::g_sounds && &CPU == &ps2::g_cpu && ps2::quick_order_differs()) PS2_EE_SYNC(ps2::side::join()); ps2::quick_order(); }); ({ if (n < 0) [[unlikely]] { STN(CPU.r[31].w, e); return UNWIND(0x3B6FD0u); } }), n && (BUDGET -= n, true)"
  --hook 3D6F30 "const u32 at = LDL(CPU.r[4].w) + 100u; !(e & 1u) && at < RAMSIZE - 4u && !(at & 3u) && (CPU.r[2].sd[0] = (s32)ps2::quick_take(at), BUDGET -= 4, true)"
  --hook 579E00 "const s32 n = e & 1u ? 0 : ps2::quick_code(true, 0x655888u, 0x655C90u, 0x655358u); n && (BUDGET -= n, true)"
  --hook 579F38 "const s32 n = e & 1u ? 0 : ps2::quick_code(false, 0x655888u, 0x655C90u, 0x655358u); n && (BUDGET -= n, true)"
  --hook 3285A8 "const u32 at = LDL(CPU.r[4].w), n = at < RAMSIZE - 4u ? LD32(RAM + at) : 0u; !(e & 1u) && n && (ST32(RAM + at, n + 1u), BUDGET -= 24, true)"
  --hook 3285F8 "const u32 at = LDL(CPU.r[4].w), n = at < RAMSIZE - 4u ? LD32(RAM + at) : 0u; !(e & 1u) && n > 1u && (ST32(RAM + at, n - 1u), BUDGET -= 24, true)"
  --hook 5B72A8 "const u32 was = CPU.cop0[12]; !(e & 1u) && (CPU.cop0[12] = was & ~0x10000u, CPU.r[2].sd[0] = was >> 16 & 1u, BUDGET -= 18, true)"
  --hook 5B72F8 "const u32 was = CPU.cop0[12]; !(e & 1u) && (CPU.cop0[12] = was | 0x10000u, CPU.r[2].sd[0] = was >> 16 & 1u, BUDGET -= 8, true)"
  --inside 5733E8 "if (RAM == ps2::g_ram && r8 < RAMSIZE && r9 < RAMSIZE && r10 > r8 + 64u && r12 > r9 + 320u) { unpack::State z{r7, h7, r6, r8, r9, r11}; const s32 n = unpack::run(z, r10, r12, r13, r30, LD32(HSP), r21, r23, BUDGET); if (n) { r7 = z.low; h7 = z.high; r6 = z.more; r8 = z.from; r9 = z.to; r11 = z.place; p8 = RAM + r8; p9 = RAM + r9; BUDGET -= n; } }"
  --inside 3271B8 "{ s32 n = 0; r3 = ps2::quick_search(r3, LD32(HSP + 16), LDL(CPU.r[16].w), n); if (n) { ST32(HSP, r3); BUDGET -= n; } }"
  --hook 4AB318 "$(native native_registers)"
  --hook 4AB350 "$(native native_send_registers)"
  --hook 49E5F8 "$(native native_list_registers)"
  --hook 49D328 "$(native native_geometry)"
  --hook 3E5BC8 "$(native native_line)"
  --inside 55CAD8 "if (r22 == 0x0055D070u) { s32 n = 0; if (native_voices(r16, r20, h20, r21, n)) { BUDGET -= n; goto L_0055CB04; } }"
  --hook 55A5F0 "$(native native_voice)"
  --inside 4557A8 "if (r17 - r6 >= 4u && r17 < 256u && native_corners(p16, r17 - r6, r7, r8)) { BUDGET -= (s32)(r17 - r6) * 51; r6 = r17; goto L_0045585C; }"
  --inside 54D8C8 "BUDGET -= 6000;"
)
