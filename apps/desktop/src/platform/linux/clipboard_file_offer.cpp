#include "clipboard.h"

#include <SDL3/SDL_clipboard.h>
#include <fcntl.h>
#include <unistd.h>

#include <map>
#include <string_view>

#include "clipboard_fuse_mount.h"
#include "rd_log.h"

namespace crossdesk {
namespace {

// URI lists contain a read-only virtual filesystem. Looking up names/sizes is
// local; opening a file requests its bytes from the peer.
class FileMount : public clipboard_detail::FileSystem {
 public:
  explicit FileMount(std::shared_ptr<ClipboardFilePromise> offer) : offer_(std::move(offer)) {}
  ~FileMount() override {
    offer_->Cancel();
    mount_.reset();
    std::error_code ec;
    if (!directory_.empty()) std::filesystem::remove(directory_, ec);
  }
  bool Start(Clipboard::FileOfferError& error) {
    std::string path = (std::filesystem::temp_directory_path() / "crossdesk-paste-XXXXXX").string();
    if (!mkdtemp(path.data())) return false;
    directory_ = path;
    // Only roots appear on the clipboard. Model descendants locally so
    // file manager lookups never start a download.
    std::map<uint32_t, std::string> folders;
    directories_["/"];
    for (size_t i = 0; i < offer_->entries().size(); ++i) {
      const auto& entry = offer_->entries()[i];
      std::string parent;
      if (entry.parent) {
        const auto found = folders.find(entry.parent);
        if (found == folders.end()) return false;
        parent = found->second;
      } else {
        const auto number = std::to_string(i);
        directories_["/"].push_back(number);
        parent = "/" + number;
      }
      const auto node = parent + "/" + entry.name;
      directories_[parent].push_back(entry.name);
      if (entry.directory) {
        folders.emplace(entry.id, node);
        directories_[node];
      } else files_.emplace(node, i);
      if (!entry.parent) paths_.push_back(directory_ + node);
    }
    bool fuse3_available = false, fuse2_available = false;
    mount_ = clipboard_detail::MountFuse3(*this, directory_, fuse3_available);
    if (!mount_) mount_ = clipboard_detail::MountFuse2(*this, directory_, fuse2_available);
    if (!mount_) {
      error = fuse3_available || fuse2_available ? Clipboard::FileOfferError::MountFailed
                                               : Clipboard::FileOfferError::UnavailableRuntime;
      LOG_WARN("Clipboard file paste requires a working FUSE 2 or 3 runtime and mount permissions");
      return false;
    }
    return true;
  }
  const auto& paths() const { return paths_; }
  const auto& offer() const { return offer_; }

  int ReadDirectory(const char* path, const std::function<int(const char*)>& fill) const override {
    if (!offer_->valid()) return -ENOENT;
    const auto found = directories_.find(path);
    if (found == directories_.end()) return -ENOENT;
    if (fill(".") || fill("..")) return 0;
    for (const auto& name : found->second)
      if (fill(name.c_str())) break;
    return 0;
  }
  int Open(const char* path, int flags, uint64_t& handle) override {
    const auto found = files_.find(path);
    if (!offer_->valid() || found == files_.end()) return -ENOENT;
    const size_t index = found->second;
    if ((flags & O_ACCMODE) != O_RDONLY) return -EACCES;
    const auto files = offer_->Wait();
    if (!files || static_cast<size_t>(index) >= files->paths.size()) return -EIO;
    auto opened = std::make_shared<Opened>();
    opened->files = files;
    opened->fd = ::open(files->paths[index].c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (opened->fd < 0) return -errno;
    std::lock_guard lock(mutex_);
    handle = ++next_;
    opened_[handle] = std::move(opened);
    return 0;
  }
  int Read(char* data, size_t size, off_t offset, uint64_t handle) override {
    std::shared_ptr<Opened> opened;
    {
      std::lock_guard lock(mutex_);
      const auto found = opened_.find(handle);
      if (found != opened_.end()) opened = found->second;
    }
    if (!opened) return -EBADF;
    const auto count = pread(opened->fd, data, size, offset);
    return count < 0 ? -errno : static_cast<int>(count);
  }
  int Release(uint64_t handle) override {
    std::lock_guard lock(mutex_);
    opened_.erase(handle);
    return 0;
  }

 private:
  struct Opened {
    int fd = -1;
    std::shared_ptr<ClipboardFilePromise::Files> files;
    ~Opened() {
      if (fd >= 0) close(fd);
    }
  };
  int Stat(const char* path, struct stat* out) const override {
    if (!offer_->valid()) return -ENOENT;
    *out = {};
    out->st_uid = getuid();
    out->st_gid = getgid();
    out->st_mode = S_IFDIR | 0500;
    out->st_nlink = 2;
    if (directories_.count(path)) return 0;
    const auto found = files_.find(path);
    if (found == files_.end()) return -ENOENT;
    out->st_mode = S_IFREG | 0400;
    out->st_nlink = 1;
    out->st_size = static_cast<off_t>(offer_->entries()[found->second].size);
    return 0;
  }
  std::map<std::string, std::vector<std::string>, std::less<>> directories_;
  std::map<std::string, size_t, std::less<>> files_;
  std::shared_ptr<ClipboardFilePromise> offer_;
  std::unique_ptr<clipboard_detail::FuseMount> mount_;
  std::string directory_;
  std::vector<std::string> paths_;
  std::mutex mutex_;
  uint64_t next_ = 0;
  std::map<uint64_t, std::shared_ptr<Opened>> opened_;
};
std::unique_ptr<FileMount> current;

// Ownership is independent of transfer cancellation. Do not clear a newer
// local copy when a remote withdrawal races the SDL cleanup callback.
struct ImageProvider {
  std::shared_ptr<ClipboardFilePromise> offer;
  std::shared_ptr<ClipboardFilePromise::Files> files;
  bool active = true;
  static const void* SDLCALL Read(void* userdata, const char* mime, size_t* size) {
    auto& self = *static_cast<ImageProvider*>(userdata);
    if (!size) return nullptr;
    *size = 0;
    if (!mime || std::string_view(mime) != "image/png" || !self.offer->valid()) return nullptr;
    if (!self.files) self.files = self.offer->WaitFor(std::chrono::seconds(5));
    if (!self.files) return nullptr;  // Keep the transfer available for a retry.
    *size = self.files->png.size();
    return self.files->png.data();
  }
  static void SDLCALL Cleanup(void* userdata) {
    auto* self = static_cast<ImageProvider*>(userdata);
    self->active = false;
    self->offer->Cancel();
  }
};
std::unique_ptr<ImageProvider> current_image;

}  // namespace

bool Clipboard::SetFileOffer(std::shared_ptr<ClipboardFilePromise> offer, FileOfferError* error) {
  FileOfferError failure = FileOfferError::PublishFailed;
  if (!error) error = &failure;
  *error = FileOfferError::PublishFailed;
  if (!offer || offer->entries().empty()) return false;
  ClearFileOffer();
  if (offer->IsImage()) {
    const char* types[] = {"image/png"};
    auto image = std::make_unique<ImageProvider>();
    image->offer = offer;
    if (!SDL_SetClipboardData(ImageProvider::Read, ImageProvider::Cleanup, image.get(), types, 1))
      return false;
    current_image = std::move(image);
    *error = FileOfferError::NoError;
    return true;
  }
  auto mount = std::make_unique<FileMount>(std::move(offer));
  if (!mount->Start(*error) || !SetFiles(mount->paths())) return false;
  current = std::move(mount);
  *error = FileOfferError::NoError;
  return true;
}
bool Clipboard::OwnsFileOffer(const std::shared_ptr<ClipboardFilePromise>& offer) {
  if (offer && offer->IsImage())
    return current_image && current_image->offer == offer && current_image->active;
  if (!current || current->offer() != offer) return false;
  const auto paths = GetFiles();
  return paths && *paths == current->paths();
}
void Clipboard::ClearFileOffer() {
  if (current_image) {
    if (current_image->active) SDL_ClearClipboardData();
    current_image.reset();
  }
  if (current && OwnsFileOffer(current->offer())) SDL_ClearClipboardData();
  current.reset();
}

}  // namespace crossdesk
