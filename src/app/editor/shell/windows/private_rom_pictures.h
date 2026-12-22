#ifndef YAZE_APP_EDITOR_SHELL_WINDOWS_PRIVATE_ROM_PICTURES_H_
#define YAZE_APP_EDITOR_SHELL_WINDOWS_PRIVATE_ROM_PICTURES_H_

#include <cstdint>
#include <memory>
#include <vector>

namespace yaze::project {
struct YazeProject;
}

namespace yaze::editor {

// Before/after overworld pictures for one private ROM comparison. The
// comparison runs once and each area is rendered when it is first selected.
class PrivateRomPictures {
 public:
  PrivateRomPictures();
  ~PrivateRomPictures();
  // Both ROMs are headerless and must stay the same for this object's life.
  // Pass a null project while another project is active: loaded pictures stay
  // visible and nothing new is compared.
  void Draw(const std::vector<uint8_t>& baseline,
            const std::vector<uint8_t>& candidate,
            const project::YazeProject* project);

 private:
  struct State;
  std::unique_ptr<State> state_;
};

}  // namespace yaze::editor

#endif  // YAZE_APP_EDITOR_SHELL_WINDOWS_PRIVATE_ROM_PICTURES_H_
