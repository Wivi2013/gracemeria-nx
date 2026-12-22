# Link flags shared by the three browser tools: an ES module whose caller runs callMain(args) on a virtual file system.
MODULE_FLAGS="-sMODULARIZE=1 -sEXPORT_ES6=1 -sINVOKE_RUN=0 -sEXIT_RUNTIME=0 -sFORCE_FILESYSTEM=1"
MODULE_FLAGS+=" -sEXPORTED_RUNTIME_METHODS=callMain,FS,ENV -sENVIRONMENT=web,worker,node"
MODULE_FLAGS+=" -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=128MB -sMAXIMUM_MEMORY=4GB -sSTACK_SIZE=16MB"
