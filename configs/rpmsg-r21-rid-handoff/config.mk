SMMU_VERSION := 3

platform-cppflags += -DBAO_R8_SMP=1 -DCPU_MASTER_FIXED=0 -DBAO_RAW_DEBUG_SAFE=1 -DBAO_LINUX_EXTERNAL=1 -DBAO_FREERTOS_R6=1
platform-cppflags += -DBAO_R19_DUAL_GUEST=1

# R21 resource smoke test uses immutable guest Stage-2 after startup.
platform-cppflags += -DSMMUV3_STATIC_STAGE2=1
