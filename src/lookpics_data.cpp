// The look list's pictures inside the .asi (mod/src/lookpics.mlp, made by tools/lookpak.py). A file of its own: coop.cpp need not be rebuilt for them.
#include <cstddef>
extern "C" {
extern const unsigned char g_lookpak[]; extern const size_t g_lookpak_size;
alignas(16) const unsigned char g_lookpak[] = {
#embed "lookpics.mlp"
};
const size_t g_lookpak_size = sizeof g_lookpak;
}
