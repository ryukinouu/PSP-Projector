# Imports of the two SystemCtrlForKernel functions declared in sysctrl.h, made with the
# PSPSDK's own macros. The numbers are the ones the custom firmware exports them under.

	.set noreorder

#include "pspimport.s"

	IMPORT_START "SystemCtrlForKernel",0x00090000
	IMPORT_FUNC  "SystemCtrlForKernel",0x159AF5CC,sctrlHENFindFunction
	IMPORT_FUNC  "SystemCtrlForKernel",0xF988C1DC,sctrlHENPatchSyscall
