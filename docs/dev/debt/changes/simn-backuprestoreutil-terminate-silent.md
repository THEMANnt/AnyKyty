# libSceBackupRestoreUtil

## add Silent stubs

- [sceBackupRestoreUtilTerminate](../../../core/libs/prx/libSceBackupRestoreUtil/Export.cpp) returns `0` without releasing anything, because `sceBackupRestoreUtilInitialize` throws and the library is never initialized here. In firmware 13.42 it clears the pointer at `0xc018`; its return value on a console is unverified. Closes when: `sceBackupRestoreUtilInitialize` is implemented.
