//===- LinuxFiles.h - Workload-owned memory file descriptions ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_OS_LINUX_LINUXFILES_H
#define NEVERD_EMULATION_OS_LINUX_LINUXFILES_H

#include "LinuxDeviceState.h"
#include "LinuxKernel.h"

#include <array>
#include <functional>
#include <memory>
#include <set>
#include <variant>

namespace neverd::emulation::linux_model {
class LinuxMemory;
class LinuxClock;
class LinuxSignals;
class LinuxTaskState;
struct WriteBuffer;
struct GuestBuffers;
bool isCanonicalFilePath(llvm::StringRef Path);
bool isDeclaredDirectory(const LinuxFileOptions &Options, llvm::StringRef Path);
llvm::Error validateFileOptions(const LinuxFileOptions &Options);
llvm::Error validateDeviceOptions(const LinuxDeviceOptions &Options,
                                  uint64_t &Bytes, uint64_t &Transactions);

class LinuxFiles {
public:
  LinuxFiles(ExecutionBackend &CPU, const MemoryLayout &Layout,
             const std::optional<LinuxFileOptions> &Options,
             const LinuxTaskState &TaskState, LinuxMemory *Memory = nullptr,
             LinuxClock *Clock = nullptr, LinuxSignals *Signals = nullptr)
      : CPU(CPU), Layout(Layout), Options(Options), TaskState(TaskState),
        Memory(Memory), Clock(Clock), Signals(Signals) {}

  void setTaskProvider(std::function<std::vector<ProcTask>()> Provider,
                       LocalTaskLookup Lookup) {
    TaskProvider = std::move(Provider);
    LookupTask = std::move(Lookup);
  }
  void setCurrentTask(uint32_t ID) { CurrentTask = ID; }
  LocalTaskState localTask(uint32_t PID) const;
  enum class ChmodTarget { Descriptor, EmptyPath, ProcLink };
  std::optional<uint64_t>
  chmodDescriptor(uint32_t FD, uint32_t Mode, ProcessResult &Result,
                  ChmodTarget Target = ChmodTarget::Descriptor);
  llvm::Expected<std::optional<uint64_t>>
  handle(ServiceKind Kind, const ProcessServiceEvent &Event,
         ProcessResult &Result, ThreadContext *Thread = nullptr,
         const std::optional<LinuxKernelOptions> &Kernel = std::nullopt);
  llvm::Expected<std::optional<uint64_t>>
  extendedAttribute(ServiceKind Kind, const ProcessServiceEvent &Event,
                    const std::optional<LinuxKernelOptions> &Kernel,
                    ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>> writeDescriptor(
      ServiceKind Kind, const ProcessServiceEvent &Event,
      const std::optional<LinuxKernelOptions> &Kernel, ProcessResult &Result,
      ThreadContext *Thread,
      std::optional<llvm::ArrayRef<llvm::StringRef>> Buffers = std::nullopt);
  struct DescriptorStatus {
    uint32_t AccessMode;
    std::optional<uint32_t> BlockSize;
    bool Directory = false;
    bool Append = false;
  };
  /// Open-description mode and unchanged filesystem block-size facts, or
  /// guest errno. This does not expose invalidated stat snapshots after writes.
  std::optional<std::variant<DescriptorStatus, uint32_t>>
  descriptorStatus(uint32_t FD, ProcessResult &Result) const;
  std::optional<uint64_t> outputError(uint32_t FD) const;
  uint32_t outputTarget(uint32_t FD) const;
  bool isDevice(uint32_t FD) const;
  std::shared_ptr<LinuxDeviceState>
  binderConnection(uint32_t FD, ProcessResult &Result) const;
  // Kernel-owned bytes; native readers separately check guest permissions.
  std::optional<BinderBufferView> binderBuffer(const LinuxDeviceState &Device,
                                               uint64_t Address,
                                               uint64_t Size) const;
  bool handlesWrite(uint32_t FD) const;
  bool hasIODescriptor(uint32_t FD) const;
  llvm::Expected<std::optional<uint64_t>>
  network(ServiceKind Kind, const ProcessServiceEvent &Event,
          const std::optional<LinuxNetworkOptions> &Network,
          ProcessResult &Result, ThreadContext *Thread = nullptr);
  /// The bytes a private mapping of FD copies, and the errno do_mmap returns
  /// after placement: EACCES for a file not open for reading, ENODEV for a
  /// description without an mmap operation. EBADF without the descriptor;
  /// none once Result records that the mapping is unmodeled.
  struct MappedFile {
    llvm::ArrayRef<uint8_t> Bytes;
    std::optional<uint64_t> AccessError;
    /// file_mmap_size_max: regular files end at the largest file offset;
    /// pipes, directories and anonymous inodes at the largest address.
    uint64_t SizeLimit = UINT64_MAX;
  };
  std::variant<MappedFile, uint64_t, std::monostate>
  mappingFile(uint32_t FD, ProcessResult &Result) const;
  /// Missing descriptor returns EBADF; another descriptor kind returns null.
  /// The borrowed catalogue identity outlives every mapping in this process.
  std::variant<std::shared_ptr<LinuxDeviceState>, uint64_t>
  mappingDevice(uint32_t FD) const;
  std::optional<uint64_t> fcntl(uint32_t FD, uint32_t Command,
                                uint32_t Argument,
                                const std::optional<LinuxKernelOptions> &Kernel,
                                ProcessResult &Result);
  std::optional<uint64_t>
  openProcessDescriptor(uint32_t PID, uint32_t Flags,
                        const LinuxKernelOptions &Kernel,
                        ProcessResult &Result);
  std::optional<uint64_t>
  processDescriptorCall(ServiceKind Kind, const ProcessServiceEvent &Event,
                        const LinuxKernelOptions &Kernel,
                        ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>> poll(ServiceKind Kind,
                                               const ProcessServiceEvent &Event,
                                               ProcessResult &Result,
                                               ThreadContext *Thread = nullptr,
                                               bool PreserveTimeout = false);
  llvm::Expected<std::optional<uint64_t>>
  epoll(ServiceKind Kind, const ProcessServiceEvent &Event,
        ProcessResult &Result, ThreadContext *Thread = nullptr);
  llvm::Expected<std::optional<uint64_t>>
  select(const ProcessServiceEvent &Event, ProcessResult &Result,
         ThreadContext *Thread = nullptr);

private:
  enum class Stream { Input, Output, Error };
  enum class PathKind {
    File,
    ProcFile,
    UnmodeledProc,
    Device,
    Directory,
    Missing,
    NotDirectory,
    SymbolicLink,
    LinkTraversal
  };
  // A pathname import can fail with guest errno independently of backend I/O.
  using Pathname = std::variant<std::string, uint32_t>;
  struct ParsedPath {
    std::string Name;
    bool RequiresDirectory;
  };
  // O_PATH retains a name or a regular file's stable identity. It does not
  // open the corresponding file operations, even for a modeled device.
  struct OpenPath {
    PathKind Kind;
    std::string Path;
    uint32_t Flags;
  };
  struct OpenFile {
    llvm::ArrayRef<uint8_t> Bytes;
    const LinuxFileMetadata *Metadata = nullptr;
    uint64_t Offset = 0;
    std::string Path;
    uint32_t Flags = 0;
    // FMODE_CREATED belongs to this open description, not the inode.
    bool Created = false;
  };
  struct MutableFile {
    std::vector<uint8_t> Bytes;
    bool Changed = false;
    bool ModeSet = false;
    // Path-backed snapshots retain their declared 4 KiB granularity. Memfds
    // use the guest page and keep seals on the object shared by duplicates.
    uint64_t PageSize = MemoryFilePageSize;
    std::optional<uint32_t> Seals;
    std::optional<LinuxFileMetadata> Metadata;
    // Fresh shmem preallocations count towards st_blocks but remain holes
    // for SEEK_DATA. The two sets are disjoint.
    std::set<uint64_t> DataPages, ReservedPages;
    void refreshAllocation();
    // Last linked pathname, used solely for /proc/<pid>/fd display.
    std::string UnlinkedPath;
  };
  struct OpenProcFile {
    std::string Path;
    uint64_t Offset = 0, Index = 0;
    uint32_t Flags = 0;
    std::string Buffer;
    size_t From = 0;
    uint64_t Capacity = 0;
  };
  struct OpenDirectory {
    std::string Path;
    uint64_t Offset = 0;
    uint32_t Flags = 0;
    std::string NextTask;
  };
  struct ProcessDescriptor {
    uint32_t PID, Flags;
  };
  struct PipeQueue;
  struct OpenPipe {
    std::shared_ptr<PipeQueue> Queue;
    uint32_t Flags;
    bool reader() const { return !(Flags & 1); }
  };
  struct EventCounter {
    uint64_t Count;
    uint32_t Flags;
    bool readable() const { return Count != 0; }
    bool canAdd(uint64_t Value) const { return Value < UINT64_MAX - Count; }
  };
  struct TimerCounter {
    int32_t ClockID;
    uint32_t Flags;
    uint64_t Interval = 0;
    // Nanoseconds from the workload epoch. An absolute timer may first
    // expire before the epoch. A disarmed timer can still retain its interval.
    std::optional<int64_t> Deadline = std::nullopt;
    struct Snapshot {
      uint64_t Ticks, Remaining;
    };
    Snapshot observe(uint64_t Now) const;
  };
  struct OpenSocket {
    uint32_t Family, Flags;
    const LinuxStreamConnection *Connection = nullptr;
    // Ordinal of the bound input contract, valid only with Connection.
    size_t ConnectionIndex = 0;
    const LinuxDatagramConnection *Datagram = nullptr;
    uint64_t Sent = 0, Received = 0;
    size_t ReceiveEvent = 0;
    // Absolute end of a quiet interval specified relative to TCP connect.
    std::optional<uint64_t> ConnectQuietEnd = std::nullopt;
    bool Failed = false;
    int64_t ReceiveTimeoutSeconds = 0, SendTimeoutSeconds = 0;
  };
  struct ReadinessFailure {
    const char *Reason = nullptr;
    // Each wait consumes its observation before any guest execution resumes.
    const OpenSocket *TCPSocket = nullptr;
    const char *TCPInterest = nullptr;
    std::optional<uint64_t> ExpiredQuietEndNS = std::nullopt;
    explicit operator bool() const { return Reason != nullptr; }
    std::optional<uint64_t> stop(ProcessResult &Result) const;
  };
  struct Readiness {
    unsigned Available = 0;
    std::optional<uint64_t> Wake;
    ReadinessFailure Unknown;
  };
  Readiness socketReadiness(const OpenSocket &Socket, unsigned Wanted) const;
  class SelectWait;
  class ReceiveWait;
  class PollWait;
  class EpollWait;
  class CounterWait;
  class PipeWait;
  struct EpollState;
  struct OpenEpoll {
    std::shared_ptr<EpollState> State;
    uint32_t Flags = 0;
  };
  size_t NextConnection = 0;
  uint32_t TCPConnectFailuresConsumed = 0;
  size_t NextDatagramConnection = 0;
  std::optional<uint64_t> receiveSocketError(OpenSocket &Socket,
                                             const LinuxNetworkReceive &Event,
                                             bool MayReturnAgain,
                                             ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>>
  connectSocket(OpenSocket *Socket, uint64_t Address, uint32_t Size,
                const LinuxNetworkOptions &Network, ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>>
  transferSocket(OpenSocket &Socket, bool Send, const GuestBuffers &Buffers,
                 ProcessResult &Result, uint32_t Flags = 0);
  llvm::Expected<std::optional<uint64_t>>
  transferDatagram(OpenSocket &Socket, bool Send, const GuestBuffers &Buffers,
                   ProcessResult &Result, uint32_t Flags = 0,
                   uint64_t PeerAddress = 0, uint64_t PeerLength = 0);
  using OpenDevice = std::shared_ptr<LinuxDeviceState>;
  using Descriptor =
      std::variant<Stream, OpenFile, ProcessDescriptor, OpenDevice,
                   OpenDirectory, OpenProcFile, OpenSocket, OpenEpoll,
                   EventCounter, TimerCounter, OpenPipe, OpenPath>;
  uint32_t directFlag() const {
    return CPU.architecture() == GuestArchitecture::X64 ? OpenDirectX64
                                                        : OpenDirectARM64;
  }
  llvm::Expected<std::optional<uint64_t>>
  openPipe(uint64_t Address, uint32_t Flags, ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>>
  pipeStore(uint64_t Address, llvm::ArrayRef<uint8_t> Bytes,
            ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>>
  readPipe(std::shared_ptr<Descriptor> Owner, GuestBuffers Output,
           ProcessResult &Result, ThreadContext *Thread);
  llvm::Expected<std::optional<uint64_t>>
  writePipe(std::shared_ptr<Descriptor> Owner,
            llvm::ArrayRef<WriteBuffer> Buffers, ProcessResult &Result,
            ThreadContext *Thread);
  Readiness pipeReadiness(const OpenPipe &End, uint32_t Events) const;
  llvm::Expected<std::optional<uint64_t>> pipeIoctl(const OpenPipe &End,
                                                    uint32_t Request,
                                                    uint64_t Argument,
                                                    ProcessResult &Result);
  uint32_t inodeStatusFlags(uint32_t Flags) const;
  llvm::Expected<std::optional<uint64_t>>
  timerFD(ServiceKind Kind, const ProcessServiceEvent &Event,
          ProcessResult &Result);
  uint64_t openEventFD(uint32_t Initial, uint32_t Flags);
  llvm::Expected<std::optional<uint64_t>>
  readCounter(std::shared_ptr<Descriptor> Owner, GuestBuffers Output,
              bool TimerIter, ProcessResult &Result, ThreadContext *Thread);
  llvm::Expected<std::optional<uint64_t>>
  writeEventFD(std::shared_ptr<Descriptor> Owner,
               llvm::ArrayRef<WriteBuffer> Buffers,
               const std::optional<LinuxKernelOptions> &Kernel,
               ProcessResult &Result, ThreadContext *Thread);
  Readiness descriptorReadiness(const Descriptor &Description,
                                uint32_t Events) const;
  llvm::Expected<std::optional<uint64_t>>
  awaitDescriptors(std::unique_ptr<KernelWait> Pending, ProcessResult &Result,
                   ThreadContext *Thread);
  llvm::Expected<std::optional<uint64_t>>
  scheduleDescriptorWait(std::unique_ptr<KernelWait> Pending,
                         ProcessResult &Result, ThreadContext *Thread,
                         const char *MissingSchedule);
  llvm::Expected<std::optional<uint64_t>>
  receiveSocket(std::shared_ptr<Descriptor> Owner, GuestBuffers Output,
                ProcessResult &Result, ThreadContext *Thread,
                uint32_t Flags = 0, uint64_t PeerAddress = 0,
                uint64_t PeerLength = 0);

  ExecutionBackend &CPU;
  const MemoryLayout &Layout;
  const std::optional<LinuxFileOptions> &Options;
  const LinuxTaskState &TaskState;
  LinuxMemory *Memory;
  LinuxClock *Clock;
  LinuxSignals *Signals;
  // All tasks share a file system context. Keep the caller's initial
  // options immutable across process runs.
  std::optional<uint32_t> CreationMask;
  uint32_t creationMask() const {
    return CreationMask.value_or(Options->DirectoryCreation->Umask);
  }
  // Descriptor numbers refer to shared open descriptions. dup preserves the
  // cursor, device transaction position and context ownership; another open
  // creates a distinct description. VMAs also retain a device's lifetime.
  std::map<uint32_t, std::shared_ptr<Descriptor>> Descriptors{
      {0, std::make_shared<Descriptor>(Stream::Input)},
      {1, std::make_shared<Descriptor>(Stream::Output)},
      {2, std::make_shared<Descriptor>(Stream::Error)}};
  // Like fdget(), exclude FMODE_PATH from data operations. Lookups for
  // close, dup, stat, dirfd, proc and descriptor flags use the table directly.
  auto findIO(uint32_t FD) const {
    auto I = Descriptors.find(FD);
    return I != Descriptors.end() &&
                   std::holds_alternative<OpenPath>(*I->second)
               ? Descriptors.end()
               : I;
  }
  std::set<uint32_t> CloseOnExec;
  std::function<std::vector<ProcTask>()> TaskProvider;
  LocalTaskLookup LookupTask;
  uint32_t CurrentTask = ThreadID;
  uint64_t IoctlTraceBytes = 0;
  // A pipe's bytes are consumed once for every description that reads it.
  uint64_t InputConsumed = 0;
  llvm::Expected<std::optional<uint64_t>>
  tracedIoctl(const ProcessServiceEvent &Event, ProcessResult &Result);
  std::vector<std::weak_ptr<LinuxDeviceState>> DeviceDescriptions;
  std::map<std::string, MutableFile> MutableFiles;
  // Pathnames bind to stable object keys. Newly created objects use internal
  // NUL-prefixed keys, distinct from every canonical initial pathname.
  // Open descriptions and write grants retain their keys across name changes.
  std::optional<std::map<std::string, std::string>> FileNames;
  std::map<std::string, uint64_t> CreatedFileLimits;
  uint32_t MemFDCreated = 0;
  std::map<std::string, uint32_t> FileCreationCounts;
  uint32_t FileRenameCount = 0;
  uint32_t FileUnlinkCount = 0;
  const std::string *fileIdentity(const std::string &Name) const;
  std::optional<std::string> fileName(const std::string &Identity) const;
  bool hasFileDescendant(const std::string &Prefix) const;
  void
  forEachFilePath(const std::function<void(const std::string &)> &Visit) const;
  std::map<std::string, LinuxFileMetadata> DirectoryMetadata;
  std::vector<std::string> CreatedDirectories;
  const LinuxFileMetadata *directoryMetadata(const std::string &Path) const;
  bool metadataGroup(uint32_t GID) const;
  bool enforceFileMode(const std::string &Identity) const;
  std::optional<uint64_t> changeMode(const std::string &Key, bool Directory,
                                     uint32_t Mode, ProcessResult &Result);
  using FileTimes = std::array<LinuxTimespec, 2>;
  using MetadataUpdate = std::variant<uint32_t, FileTimes>;
  std::optional<uint64_t> updateMetadata(const std::string &Key, bool Directory,
                                         const MetadataUpdate &Update,
                                         ProcessResult &Result);
  std::optional<uint64_t> updateDescriptor(uint32_t FD,
                                           const MetadataUpdate &Update,
                                           ProcessResult &Result,
                                           ChmodTarget Target);
  llvm::Expected<std::optional<uint64_t>>
  updateMetadataAt(uint32_t Directory, uint64_t Address,
                   const MetadataUpdate &Update, ProcessResult &Result,
                   uint32_t Flags = 0);
  llvm::Expected<std::optional<uint64_t>>
  utimensAt(uint32_t Directory, uint64_t Address, uint64_t TimesAddress,
            uint32_t Flags, ProcessResult &Result);
  uint32_t metadataPermissions(const LinuxFileMetadata &Metadata) const;
  std::map<std::string, uint64_t> Inodes;
  std::set<uint64_t> UsedInodes;
  uint64_t NextInode = 1;

  bool liveProcFDs() const {
    return Options->DynamicProcFDs || Options->DynamicProc;
  }
  std::vector<ProcTask> procTasks() const;
  std::string procPath(llvm::StringRef Path) const;
  std::optional<PathKind> procKind(const std::string &Path,
                                   bool Directory) const;
  std::optional<std::string> procLink(const std::string &Path) const;
  struct ProcEntry {
    std::string Name;
    uint64_t Cookie;
    uint8_t Type;
  };
  std::optional<std::vector<ProcEntry>>
  procEntries(const std::string &Path) const;
  llvm::Expected<std::optional<uint64_t>> readProc(OpenProcFile &File,
                                                   const GuestBuffers &Output,
                                                   ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>> seekProc(OpenProcFile &File,
                                                   uint64_t Offset,
                                                   uint32_t Whence,
                                                   ProcessResult &Result);
  using ProcRecords = std::vector<std::pair<uint64_t, std::string>>;
  bool growProcBuffer(OpenProcFile &File, uint64_t Size, ProcessResult &Result);
  llvm::Expected<std::optional<ProcRecords>>
  procRecords(const OpenProcFile &File, ProcessResult &Result, uint64_t &Error);
  void opened(uint32_t FD, uint32_t Flags);
  MutableFile &mutableFile(const std::string &Path);
  std::optional<uint64_t> fileWriteLimit(const std::string &Identity) const;
  bool tracksFileMetadata(const std::string &Identity) const;
  const LinuxFileMetadata *fileMetadata(const std::string &Path) const;
  bool touchWrite(MutableFile &File, ProcessResult &Result);
  bool resizeFile(MutableFile &File, uint64_t Length, ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>> truncateFile(ServiceKind Kind,
                                                       uint64_t Target,
                                                       uint64_t Length,
                                                       ProcessResult &Result);
  std::optional<uint64_t> fallocateFile(uint32_t FD, uint32_t Mode,
                                        uint64_t Offset, uint64_t Length,
                                        ProcessResult &Result);
  void allocateWrittenPages(MutableFile &File, uint64_t Begin, uint64_t Size);
  llvm::ArrayRef<uint8_t> fileBytes(const OpenFile &File) const;
  std::optional<std::string> descriptorPath(uint32_t FD) const;
  std::optional<uint32_t> procDescriptor(llvm::StringRef Path) const;
  llvm::Expected<uint64_t> inode(const std::string &Path);
  llvm::Expected<std::optional<uint64_t>>
  directoryEntries(uint32_t FD, uint64_t Address, uint32_t Size,
                   ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>>
  writeFile(OpenFile &File, llvm::ArrayRef<WriteBuffer> Buffers,
            ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>>
  transferFile(ServiceKind Kind, const ProcessServiceEvent &Event,
               ProcessResult &Result);

  static std::optional<uint64_t> unsupported(ProcessResult &Result,
                                             const char *Reason);
  uint32_t nextDescriptor(uint32_t Minimum = 0) const;
  llvm::Expected<Pathname> readPath(uint64_t Address, bool AllowEmpty = false,
                                    uint64_t Limit = FilePathLimit);
  llvm::Expected<std::optional<uint64_t>>
  createMemFD(uint64_t Address, uint32_t Flags,
              const std::optional<LinuxKernelOptions> &Kernel,
              ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>> readAttributeName(uint64_t Address,
                                                            std::string &Name);
  // A lookup either produces a path, returns a Linux errno or records
  // an unsupported form in the process report (neither field is set).
  struct PathWalk {
    std::optional<ParsedPath> Path;
    std::optional<uint64_t> Error;
  };
  PathWalk walkPath(llvm::StringRef Name, uint32_t DirectoryFD,
                    ProcessResult &Result) const;
  static std::optional<ParsedPath> parsePath(llvm::StringRef Path);
  // File name changes may reorder directory entries. An open description
  // is safe at offset zero, including after a rewind through a duplicate.
  bool hasDirectoryCursor(llvm::StringRef Parent) const;
  PathKind lookupPath(const std::string &Path,
                      bool RequiresDirectory = false) const;
  llvm::Expected<std::optional<uint64_t>>
  readLink(uint32_t Directory, uint64_t Path, uint64_t Address, uint32_t Size,
           ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>>
  access(uint32_t DirectoryFD, uint64_t Address, uint32_t Mode,
         ProcessResult &Result, uint32_t Flags = 0);
  llvm::Expected<std::optional<uint64_t>> makeDirectory(uint32_t DirectoryFD,
                                                        uint64_t Address,
                                                        uint32_t Mode,
                                                        ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>> createFile(const std::string &Path,
                                                     uint32_t Flags,
                                                     uint32_t Mode, uint32_t FD,
                                                     ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>>
  open(uint64_t Address, uint32_t Flags, uint32_t Mode, ProcessResult &Result,
       uint32_t Directory = AtCurrentDirectory,
       std::optional<uint32_t> Resolve = std::nullopt);
  llvm::Expected<std::optional<uint64_t>>
  openAt2(uint32_t Directory, uint64_t Address, uint64_t How, uint64_t Size,
          const std::optional<LinuxKernelOptions> &Kernel,
          ProcessResult &Result);
  PathWalk walkOpenAt2(llvm::StringRef Name, uint32_t Directory, uint32_t Flags,
                       uint32_t Resolve, ProcessResult &Result) const;
  llvm::Expected<std::optional<uint64_t>>
  getWorkingDirectory(uint64_t Address, uint64_t Size, ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>> unlinkPath(uint32_t DirectoryFD,
                                                     uint64_t Address,
                                                     uint32_t Flags,
                                                     ProcessResult &Result);
  void retireFileName(const std::string &Key, std::string Name,
                      LinuxTimespec Now);
  llvm::Expected<std::optional<uint64_t>>
  renameFile(uint32_t OldDirectoryFD, uint64_t OldAddress,
             uint32_t NewDirectoryFD, uint64_t NewAddress, uint32_t Flags,
             ProcessResult &Result);
  llvm::Expected<uint64_t> read(OpenFile &File, const GuestBuffers &Output);
  /// Transfer at an explicit LP64 offset without advancing the shared cursor.
  llvm::Expected<std::optional<uint64_t>>
  positionedIO(ServiceKind Kind, const ProcessServiceEvent &Event,
               const std::optional<LinuxKernelOptions> &Kernel,
               ProcessResult &Result);
  /// Reads the declared standard input pipe, then end of file.
  llvm::Expected<std::optional<uint64_t>> readInput(const GuestBuffers &Output,
                                                    ProcessResult &Result);
  /// The declared pipe observation for a standard stream, if any.
  const LinuxFileMetadata *streamMetadata(Stream S) const;
  uint64_t seek(OpenFile &File, uint64_t Offset, uint32_t Whence);
  llvm::Expected<std::optional<uint64_t>> close(uint32_t FD,
                                                ProcessResult &Result);
  std::optional<uint64_t> closeRange(uint32_t First, uint32_t Last,
                                     uint32_t Flags, ProcessResult &Result);
  std::optional<uint64_t> syncFile(ServiceKind Kind, uint32_t FD,
                                   uint64_t Offset, uint64_t Bytes,
                                   uint32_t Flags, ProcessResult &Result) const;
  std::optional<uint64_t> duplicate(ServiceKind Kind, uint32_t Old,
                                    uint32_t New, uint32_t Flags,
                                    ProcessResult &Result);
  bool canRelease(const std::shared_ptr<Descriptor> &Description,
                  long References = 1) const;
  llvm::Expected<unsigned> readWaitTimespec(uint64_t Address,
                                            LinuxTimespec &Duration);
  llvm::Expected<std::optional<uint64_t>> binderIoctl(LinuxDeviceState &Device,
                                                      uint32_t Request,
                                                      uint64_t Argument,
                                                      ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>>
  binderCommand(LinuxDeviceState &Device, uint32_t Command,
                llvm::ArrayRef<uint8_t> Data, ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>>
  binderReadWork(LinuxDeviceState &Device, uint64_t Address, uint64_t Size,
                 ProcessResult &Result);
  std::shared_ptr<LinuxDeviceState> binderOwner(LinuxDeviceState &Device) const;
  uint32_t binderRetainHandle(LinuxDeviceState &Device,
                              const std::shared_ptr<BinderNode> &Node,
                              bool Strong,
                              std::optional<uint32_t> OwnerThread = {});
  void binderReleaseHandle(LinuxDeviceState &Device, uint32_t Handle,
                           bool Strong);
  bool binderReleaseBuffer(LinuxDeviceState &Device, const BinderBuffer &Buffer,
                           ProcessResult &Result);
  std::optional<uint64_t> binderReferenceCommand(LinuxDeviceState &Device,
                                                 uint32_t Command,
                                                 llvm::ArrayRef<uint8_t> Data,
                                                 ProcessResult &Result);
  enum class BinderObjectTranslation { Translated, Rejected, Unsupported };
  // Rejection retains the translated prefix for driver cleanup. Unsupported
  // profiles stop before acquiring references or changing the payload.
  BinderObjectTranslation binderTranslateObjects(LinuxDeviceState &Source,
                                                 LinuxDeviceState &Target,
                                                 std::vector<uint8_t> &Payload,
                                                 BinderBuffer &Buffer,
                                                 ProcessResult &Result);
  uint8_t binderNodeCommands(const BinderNode &Node,
                             std::vector<uint8_t> &Output) const;
  void binderCommitNode(const std::shared_ptr<BinderNode> &Node,
                        uint8_t Events);
  llvm::Expected<std::optional<uint64_t>> contextIoctl(LinuxDeviceState &Device,
                                                       uint32_t Request,
                                                       uint64_t Argument,
                                                       ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>>
  gpuObjectIoctl(LinuxDeviceState &Device, uint32_t Request, uint64_t Argument,
                 ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>> gpuIoctl(LinuxDeviceState &Device,
                                                   uint32_t Request,
                                                   uint64_t Argument,
                                                   ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>> deviceIoctl(uint32_t FD,
                                                      uint32_t Request,
                                                      uint64_t Argument,
                                                      ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>>
  readDescriptor(ServiceKind Kind, uint32_t FD, uint64_t Address, uint64_t Size,
                 const std::optional<LinuxKernelOptions> &Kernel,
                 ProcessResult &Result, ThreadContext *Thread);
  llvm::Expected<std::optional<uint64_t>> seekDescriptor(uint32_t FD,
                                                         uint64_t Offset,
                                                         uint32_t Whence,
                                                         ProcessResult &Result);
  struct StatusOutput {
    uint64_t Address;
    std::optional<uint32_t> StatxMask = {};
  };
  llvm::Expected<std::optional<uint64_t>>
  status(const LinuxFileMetadata &Metadata, StatusOutput Output,
         ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>>
  statusDescriptor(uint32_t FD, StatusOutput Output, ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>>
  statusAt(uint32_t Directory, uint64_t Path, StatusOutput Output,
           uint32_t Flags, ProcessResult &Result,
           const std::optional<LinuxKernelOptions> &Kernel = {});
  llvm::Expected<std::optional<uint64_t>>
  fileSystemStatus(uint64_t Path, ProcessResult &Result);
  std::optional<uint64_t> fileSystemStatusDescriptor(uint32_t FD,
                                                     ProcessResult &Result);
};
} // namespace neverd::emulation::linux_model
#endif
