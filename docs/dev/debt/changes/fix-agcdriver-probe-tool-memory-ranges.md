# libSceAgcDriver

## add Silent stubs

- [sceAgcDriverAllocateToolMemoryForGpuReset and sceAgcDriverGetAllocatedToolMemoryForGpuReset guest ranges](../../../core/libs/prx/libSceAgcDriver/Unimplemented.cpp) (libSceAgcDriver) - the 12-byte range is cleared through the guest copy helper with `errno` preserved. The call returns `0x8A6D0001` for null ranges and after successful or failed copies. A failed copy can leave part of the range cleared, depending on the host. Console behavior on unmapped memory is unmeasured.
