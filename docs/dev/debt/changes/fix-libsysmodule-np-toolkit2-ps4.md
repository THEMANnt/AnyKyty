# libSceSysmodule

## change which ids a PS4 process on a PS5 accepts

- [sceSysmoduleIsLoaded, sceSysmoduleLoadModule, sceSysmoduleUnloadModule](../../../core/libs/prx/libSceSysmodule/Export.cpp) (libSceSysmodule) - which ids a PS4 process on a PS5 accepts or rejects was not measured. In a PS4 process (`sceKernelIsPs4Process`) the three calls also accept five of the 51 ids above, each passed to `sceSysmoduleLoadModule` by a title that fails without it: from a title, 0x0097 (`libSceNpParty`, at 0x1b45419; asserts), 0x00b2 (`libSceNpProfileDialog`, at 0x1b42c22; skips the next five calls) and 0x00a2 (`libSceInvitationDialog`, at 0x1b42c3e); from another, 0x00d7 (`libSceDiscMap`, at 0x395ee in its `libSceFios2.prx`; `sceFiosInitialize` fails); from a third, 0x0102 (`libSceNpToolkit2`, at 0x1c470a; its NP toolkit init asserts). Read from the titles' code and runs, not measured on a console. The other 46 stay rejected in a PS4 process until a title is seen to pass one of them.
