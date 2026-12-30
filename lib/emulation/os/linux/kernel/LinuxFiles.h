//===- LinuxFiles.h - Workload-owned memory file descriptions ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_OS_LINUX_LINUXFILES_H
#define NEVERD_EMULATION_OS_LINUX_LINUXFILES_H

#include "LinuxDeviceState.h"
#include "LinuxKernel.h"

#include <functional>
#include <memory>
#include <set>
#include <variant>

namespace neverd::emulation::linux_model {
class LinuxMemory;
class LinuxClock;
struct WriteBuffer;
bool isCanonicalFilePath(llvm::StringRef Path);
bool isDeclaredDirectory(const LinuxFileOptions &Options, llvm::StringRef Path);
llvm::Error validateFileOptions(const LinuxFileOptions &Options);
llvm::Error validateDeviceOptions(const LinuxDeviceOptions &Options,
                                  uint64_t &Bytes, uint64_t &Transactions);

class LinuxFiles {
public:
  LinuxFiles(ExecutionBackend &CPU, const MemoryLayout &Layout,
             const std::optional<LinuxFileOptions> &Options,
             LinuxMemory *Memory = nullptr, LinuxClock *Clock = nullptr)
      : CPU(CPU), Layout(Layout), Options(Options), Memory(Memory),
        Clock(Clock) {}

  void setTaskProvider(std::function<std::vector<ProcTask>()> Provider) {
    TaskProvider = std::move(Provider);
  }
  void setCurrentTask(uint32_t ID) { CurrentTask = ID; }
  llvm::Expected<std::optional<uint64_t>>
  handle(ServiceKind Kind, const ProcessServiceEvent &Event,
         ProcessResult &Result, ThreadContext *Thread = nullptr);
  llvm::Expected<std::optional<uint64_t>>
  extendedAttribute(ServiceKind Kind, const ProcessServiceEvent &Event,
                    const std::optional<LinuxKernelOptions> &Kernel,
                    ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>> writeDescriptor(
      ServiceKind Kind, const ProcessServiceEvent &Event,
      const std::optional<LinuxKernelOptions> &Kernel, ProcessResult &Result,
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
  bool isSocket(uint32_t FD) const;
  llvm::Expected<std::optional<uint64_t>>
  network(ServiceKind Kind, const ProcessServiceEvent &Event,
          const std::optional<LinuxNetworkOptions> &Network,
          ProcessResult &Result, ThreadContext *Thread = nullptr);
  bool isRegularFile(uint32_t FD) const;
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
  std::optional<uint64_t>
  openProcessDescriptor(uint32_t PID, uint32_t Flags,
                        const LinuxKernelOptions &Kernel, ProcessResult &Result,
                        bool DynamicThreads = false);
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
  struct OpenFile {
    llvm::ArrayRef<uint8_t> Bytes;
    const LinuxFileMetadata *Metadata = nullptr;
    uint64_t Offset = 0;
    std::string Path;
    uint32_t Flags = 0;
  };
  struct MutableFile {
    std::vector<uint8_t> Bytes;
    bool Changed = false;
    std::optional<LinuxFileMetadata> Metadata;
    std::set<uint64_t> AllocatedPages;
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
  struct EpollState;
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
  transferSocket(OpenSocket &Socket, bool Send, uint64_t Address, uint64_t Size,
                 ProcessResult &Result, uint32_t Flags = 0);
  llvm::Expected<std::optional<uint64_t>>
  transferDatagram(OpenSocket &Socket, bool Send, uint64_t Address,
                   uint64_t Size, ProcessResult &Result, uint32_t Flags = 0,
                   uint64_t PeerAddress = 0, uint64_t PeerLength = 0);
  using OpenDevice = std::shared_ptr<LinuxDeviceState>;
  using Descriptor = std::variant<Stream, OpenFile, ProcessDescriptor,
                                  OpenDevice, OpenDirectory, OpenProcFile,
                                  OpenSocket, std::shared_ptr<EpollState>>;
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
  receiveSocket(std::shared_ptr<Descriptor> Owner, uint64_t Address,
                uint64_t Size, ProcessResult &Result, ThreadContext *Thread,
                uint32_t Flags = 0, uint64_t PeerAddress = 0,
                uint64_t PeerLength = 0);

  ExecutionBackend &CPU;
  const MemoryLayout &Layout;
  const std::optional<LinuxFileOptions> &Options;
  LinuxMemory *Memory;
  LinuxClock *Clock;
  // Descriptor numbers refer to shared open descriptions. dup preserves the
  // cursor, device transaction position and context ownership; another open
  // creates a distinct description. VMAs also retain a device's lifetime.
  std::map<uint32_t, std::shared_ptr<Descriptor>> Descriptors{
      {0, std::make_shared<Descriptor>(Stream::Input)},
      {1, std::make_shared<Descriptor>(Stream::Output)},
      {2, std::make_shared<Descriptor>(Stream::Error)}};
  std::set<uint32_t> CloseOnExec;
  std::function<std::vector<ProcTask>()> TaskProvider;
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
  static uint32_t metadataPermissions(const LinuxFileMetadata &Metadata);
  bool canSearchPath(const std::string &Path) const;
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
                                                   uint64_t Address,
                                                   uint64_t Size,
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

  static std::optional<uint64_t> unsupported(ProcessResult &Result,
                                             const char *Reason);
  uint32_t nextDescriptor() const;
  llvm::Expected<Pathname> readPath(uint64_t Address, bool AllowEmpty = false);
  llvm::Expected<std::optional<uint64_t>> attributeNameError(uint64_t Address);
  static std::optional<ParsedPath> parsePath(llvm::StringRef Path);
  /// Name as Linux resolves it from Directory: an absolute name alone, and a
  /// relative one under the declared working directory when Directory is
  /// AT_FDCWD. Relative names elsewhere, and without a working directory,
  /// have none.
  std::optional<ParsedPath> resolvePath(llvm::StringRef Name,
                                        uint32_t Directory) const;
  PathKind lookupPath(const std::string &Path,
                      bool RequiresDirectory = false) const;
  llvm::Expected<std::optional<uint64_t>>
  readLink(uint32_t Directory, uint64_t Path, uint64_t Address, uint32_t Size,
           ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>> access(uint32_t DirectoryFD,
                                                 uint64_t Address,
                                                 uint32_t Mode,
                                                 ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>> makeDirectory(uint32_t DirectoryFD,
                                                        uint64_t Address,
                                                        uint32_t Mode,
                                                        ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>>
  createFile(const std::string &Path, uint32_t Flags, uint32_t Mode,
             uint32_t FD, bool SearchAncestors, ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>>
  open(uint64_t Address, uint32_t Flags, uint32_t Mode, ProcessResult &Result,
       uint32_t Directory = AtCurrentDirectory);
  llvm::Expected<std::optional<uint64_t>>
  getWorkingDirectory(uint64_t Address, uint64_t Size, ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>> unlinkPath(uint32_t DirectoryFD,
                                                     uint64_t Address,
                                                     uint32_t Flags,
                                                     ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>> renameFile(uint32_t OldDirectoryFD,
                                                     uint64_t OldAddress,
                                                     uint32_t NewDirectoryFD,
                                                     uint64_t NewAddress,
                                                     ProcessResult &Result);
  llvm::Expected<uint64_t> read(OpenFile &File, uint64_t Address,
                                uint64_t Size);
  /// pread64: a read at Offset that leaves the description's cursor alone.
  llvm::Expected<std::optional<uint64_t>> readAt(uint32_t FD, uint64_t Address,
                                                 uint64_t Size, uint64_t Offset,
                                                 ProcessResult &Result);
  /// Reads the declared standard input pipe, then end of file.
  llvm::Expected<std::optional<uint64_t>>
  readInput(uint64_t Address, uint64_t Size, ProcessResult &Result);
  /// The declared pipe observation for a standard stream, if any.
  const LinuxFileMetadata *streamMetadata(Stream S) const;
  uint64_t seek(OpenFile &File, uint64_t Offset, uint32_t Whence);
  llvm::Expected<std::optional<uint64_t>> close(uint32_t FD,
                                                ProcessResult &Result);
  std::optional<uint64_t> duplicate(ServiceKind Kind, uint32_t Old,
                                    uint32_t New, uint32_t Flags,
                                    ProcessResult &Result);
  bool canRelease(const std::shared_ptr<Descriptor> &Description) const;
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
  readDescriptor(uint32_t FD, uint64_t Address, uint64_t Size,
                 ProcessResult &Result, ThreadContext *Thread);
  llvm::Expected<std::optional<uint64_t>> seekDescriptor(uint32_t FD,
                                                         uint64_t Offset,
                                                         uint32_t Whence,
                                                         ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>>
  status(const LinuxFileMetadata &Metadata, uint64_t Address,
         ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>>
  statusDescriptor(uint32_t FD, uint64_t Address, ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>>
  statusAt(uint32_t Directory, uint64_t Path, uint64_t Address, uint32_t Flags,
           ProcessResult &Result);
  llvm::Expected<std::optional<uint64_t>>
  fileSystemStatus(uint64_t Path, ProcessResult &Result);
  std::optional<uint64_t> fileSystemStatusDescriptor(uint32_t FD,
                                                     ProcessResult &Result);
};
} // namespace neverd::emulation::linux_model
#endif
