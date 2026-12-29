def my_signal_handler (event):
  if (isinstance(event, gdb.SignalEvent)):
    gdb.execute("thread apply all bt")
    gdb.execute("q 2")
def my_exit_handler (event):
    if isinstance(event, gdb.ExitedEvent):
        if hasattr(event, 'exit_code'):
            gdb.execute("q " + str(int(event.exit_code)))
def is_single_step_trap ():
    try:
        # TRAP_TRACE is 2 on both Linux and FreeBSD.
        return int(gdb.parse_and_eval("$_siginfo.si_code")) == 2
    except gdb.error:
        return False

gdb.events.stop.connect(my_signal_handler)
gdb.events.exited.connect(my_exit_handler)
# After target remote, as under qemu-user, the inferior exists and is stopped at its entry point.
attached = gdb.selected_inferior().pid != 0
gdb.execute("set confirm off")
gdb.execute("set pagination off")
if not attached:
    gdb.execute("set disable-randomization on")
    # Windows gives floormat a 1 MiB stack. The wrapper limits floormat's stack without lowering gdb's.
    gdb.execute("set exec-wrapper sh -c 'ulimit -S -s 1024 && exec \"$@\"' sh")
gdb.execute("set print thread-events off")
gdb.execute("c" if attached else "r")
# gdb never makes a SignalEvent for SIGTRAP. On FreeBSD it sometimes reports one after its own single step.
while gdb.selected_inferior().pid != 0 and is_single_step_trap():
    gdb.execute("c")
if gdb.selected_inferior().pid != 0:
    gdb.execute("thread apply all bt")
    gdb.execute("q 2")
gdb.execute("q 1")
