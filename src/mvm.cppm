// luban.mvm: the machine a kernel is given. What is asked for and what can be given (`:spec`), what the
// machine has where (`:board`), where a kernel and the description of its machine are placed (`:boot`), and
// the running machine (`:machine`):
// processors and devices are passed in through openhal's contracts, memory, events and connections come
// from openkal. What must not hold the machine back is done on contexts of its own (`:contexts`).
export module luban.mvm;

export import luban.mvm.spec;
export import luban.mvm.board;
export import luban.mvm.boot;
export import luban.mvm.contexts;
export import luban.mvm.files;
export import luban.mvm.machine;
