#pragma once
// Include after cstdint/cstring/stdexcept. Works inside the host's anonymous
// namespace and in the standalone format probe without owning any GL state.
inline size_t movie_rgba_byte_size(int width,int height) {
    if(width<=0||height<=0||uint64_t(width)*uint64_t(height)>16u*1024*1024)
        throw std::runtime_error("movie direct RGBA geometry");
    return size_t(width)*size_t(height)*4;
}
inline void movie_copy_bottom_up_rgba(uint8_t* destination,size_t destination_bytes,
                                      const uint8_t* source,size_t source_bytes,
                                      int width,int height) {
    const auto bytes=movie_rgba_byte_size(width,height);
    if(!destination||!source||destination_bytes<bytes||source_bytes<bytes)
        throw std::runtime_error("movie direct RGBA capacity");
    const size_t pitch=size_t(width)*4;
    for(int y=0;y<height;++y)
        std::memcpy(destination+size_t(y)*pitch,source+size_t(height-1-y)*pitch,pitch);
}
