# How Thaw works

[README](../README.md) · [limits](limits.md) · [commands](commands.md)

## Freezing

1. **Stop.** `thaw freeze` opens `/proc/<pid>/as` for writing, which makes it
   the process's debugger, and issues `DCMD_PROC_STOP`. It then waits until
   every thread has come to rest, that is, shows as stopped or as blocked in
   a kernel call: a thread that was executing at that moment gets there a
   little later, and until then its registers are not final. A thread that
   has not got there after two seconds ends the freeze: nothing is written
   and the process runs on. If Thaw dies, the kernel lets the process run
   again (run-on-last-close).
2. **Pick a good moment.** A thread that is in the middle of a request to a
   file server, or a channel with pulses already queued, would lose something.
   In that case the process is let run for a millisecond and stopped again,
   up to 40 times.
3. **Threads.** For every thread: state, the kernel call it is blocked in,
   general and floating-point registers (`DCMD_PROC_GETGREG/GETFPREG`),
   scheduling parameters, name, signal mask and the address of its
   thread-local block. The state is read before and after the registers and
   must be the same both times, because a stopped process still has kernel
   calls completed for it: a sleep runs out, a pulse or a reply arrives.
4. **Descriptors.** `ConnectServerInfo()` lists the connections. For each one
   Thaw does what `pidin fds` does: it attaches to the same server and sends
   the standard `_IO_DUP` message, which gives it its own descriptor for the
   same open file. Path, open flags, position and type then come from
   ordinary calls. Two descriptors share one open file if moving the
   position of one moves the other.
5. **Channels and timers** come from `DCMD_PROC_CHANNELS` and
   `DCMD_PROC_TIMERS`, including the time left until a timer fires.
6. **Memory.** `/proc/<pid>/pmap` lists the mappings; pages are read through
   the `as` file. All-zero pages are skipped. A read-only mapping of a file
   that still equals the file is stored as path, offset and checksum instead
   of contents, so the image of a small program is around 150 KB.
7. **Check.** When the memory has been read, Thaw looks at every thread once
   more. If one of them finished a kernel call in the meantime, what was
   saved of it no longer fits, and the kernel may have written a result into
   memory that was already read. Thaw then reads the process again; a pass
   also gives up early as soon as it sees this happen. Each thread can do
   this only once, because afterwards it is stopped for good, so this ends
   after at most as many passes as there are threads. Should it not, Thaw
   gives up and writes nothing: only a pass in which no thread moved makes
   an image. A thread that was merely asleep is exempt: it is saved as
   sleeping and starts that sleep again either way.
8. **Afterwards** the process runs on (a snapshot), is ended (`-k`), or is
   left suspended (`-s`). For the last two the order matters. A process that
   got one more time slice would repeat an action, such as a line in a log
   file, that the restored copy performs too; and an image must not be
   usable while its original can still run. So Thaw first puts every thread
   on hold, and only then writes the last eight bytes of the image, without
   which no restore accepts it (see below). If a thread cannot be held, or
   Thaw is interrupted before that point, the image stays incomplete and the
   process is let go. To end the process, Thaw then detaches, sends the kill
   signal and releases a single thread, which the kernel ends before it
   reaches user code.

## The image

A header, tables of threads, memory regions, connections, channels and
timers, then `{address, 4096 bytes}` records, an end mark and, as the last
eight bytes, a checksum (64-bit FNV-1a) of everything before it. It is
written in one pass and can be a file or a pipe. `thaw info` prints it in
readable form.

Nothing is made of an image that is not whole. `thaw restore` reads all of
it and compares the checksum before it starts anything; the restorer
compares it once more for what it has in fact loaded; `thaw info` checks it
too. A transfer that was cut off, a changed byte anywhere, a file that was
overwritten in part: each is refused with its reason, and no process comes
of it. For an image made with `-k` or `-s` the checksum says one thing more:
it is written only after the original has been put on hold, so whoever holds
a complete image of that kind knows that the original is not running.

The checksum finds damage. It is not a signature: it does not stop someone
who alters an image on purpose and writes a new checksum behind it. What
follows the checksum in a file is not part of the image and is ignored.

## Thawing

QNX has no call to create a thread or map memory in another process, so a
process has to rebuild itself and then be given its old registers from
outside. `thaw restore` therefore plays two parts:

- The **restorer** is a second copy of `thaw`, started through a link that
  carries the program's name and with the program's own arguments. It maps
  the memory at the original addresses, recreates channels, threads,
  descriptors, connections and timers under their old numbers (plugging gaps
  with placeholders that are removed again), points each thread at the
  thread-local data of the thread it stands in for (`_NTO_TCTL_TLS_SET_TP`)
  and parks all of them in a loop that makes no kernel calls. If an address
  the image needs is taken by the restorer's own mappings, it is started
  again with a new address-space layout.
- The **controller**, the original `thaw restore`, then acts as a debugger:
  it stops the restorer, waits until every one of its threads shows as
  stopped, loads every thread's registers, sets priorities,
  unmaps the restorer's own code, heap and parking stacks from the outside
  (`munmap_peer()`), and lets the process run. From that instruction on it
  is the frozen program.

## Threads that were inside a kernel call

A thread blocked in the kernel is reported with its program counter just
behind the `syscall` instruction of a C-library stub and its argument
registers intact. That makes three continuations possible:

| The thread was | It continues by |
|---|---|
| executing program code | simply running on |
| in `nanosleep`, `MsgReceive`, a semaphore or mutex wait, `pthread_join`, `sigwaitinfo` ... | entering the same kernel call again (program counter moved back by the two bytes of `syscall`) |
| waiting on a condition variable | acquiring the mutex and returning: a spurious wake-up, which every correct condition-variable loop handles |
| in a wait with a timeout | returning `ETIMEDOUT` once, because the deadline cannot be carried over |

## Lock owners

A locked mutex stores the id of the owning thread, and that id contains part
of the process id, which changes. While the pages are loaded, the restorer
rewrites these owner words (a lock is recognisable as two words: flags with a
small count, then an owner that was a thread of the old process), the copy
each thread keeps in its thread-local block, and a copy a thread may hold in
a register if it was stopped in the middle of locking or unlocking.

## Clock rate

The C library computes `clock_gettime()` from the CPU's cycle counter and
the number of cycles per second, which it reads from the system page once and
then keeps. That number belongs to the machine: another machine may count at
another rate, and even two identical virtual machines measure it slightly
differently at boot. A program that kept the old number would read clocks
that run fast or slow: before Thaw corrected this, a program moved in our
two-VM test read clocks that were 3 seconds off on a machine that had been
up for a quarter of an hour, and the error grew with the uptime.

The image therefore records the rate of the machine it was made on. If the
new machine's rate differs, the restorer gives the library's own copies the
new rate. Which words those are is not guessed, neither from their value
nor from where they lie:

- **The value is not enough.** A program may keep the same number for
  purposes of its own. The first version looked for the number anywhere in
  writable memory, and changed such a variable in a reviewer's test program.
- **The place is not enough either.** The second version changed every such
  word in the writable data of the C library. But that memory also holds the
  pool from which the first small `malloc()` blocks are served, so part of
  it is the program's data. Our own two-machine test caught that version
  changing a number its test program had put on the heap.

A word is the library's variable if the library says so itself: its table
of exported symbols lists an 8-byte data object at exactly that address, or
its own code addresses that word directly. The C library exports the
variable. The runtime linker carries a private copy of parts of the C
library, this variable included, and exports nothing of it; there the
reference in its code is the evidence. The image names the file every
mapping came from, and each file's own header, mapped at the start of the
object, leads to its code, its data and its symbol table. In the programs
tested that makes two words, one in each of the two, and `thaw restore -v`
reports the number. This also works for a process that has been thawed
before: its program text is mapped from the same files again and is still
labelled with them, wherever its data has gone.

Whatever else holds the same number stays as it is: it is the program's own
data, or a value that some function had on its stack at that moment.
`thaw restore -v` says how many such words there are. For a program that is
known to compute time from its own copy, `thaw restore -c` changes those
words as well.

When the library cannot be located, the restore is refused and the process
stays where it is. That is the case for a statically linked program, and
for one that was restored from a self-contained image (`freeze -a`) before:
its text was loaded from the image then, and its memory no longer says which
file it came from. The same goes for a library that holds the old rate only
in words it neither declares nor addresses. `thaw restore -c` is the way to
send such a program all the same; every word that holds the old rate is
then changed, wherever it is.
