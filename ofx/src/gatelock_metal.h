#pragma once
#include <stdexcept>
namespace gatelock {
struct Similarity;
namespace metal {
#ifdef __APPLE__
bool available();
const char* deviceName();
void readRect(const void*, int, int, int, int, int, int, float*, void*);
void copy(const void*, void*, int, int, int, int, void*);
void shift(const void*, void*, int, int, int, int, double, double, int, void*, bool, const Similarity* = nullptr);
// CPU-buffer hosts (including Nuke) still execute the resampling on Metal.
const char* shiftHost(const void*, void*, int, int, int, int, int, double, double, int, bool, const Similarity* = nullptr);
#else
inline bool available() { return false; }
inline const char* deviceName() { return "unavailable"; }
inline void readRect(const void*,int,int,int,int,int,int,float*,void*) { throw std::runtime_error("Metal unavailable"); }
inline void copy(const void*,void*,int,int,int,int,void*) { throw std::runtime_error("Metal unavailable"); }
inline void shift(const void*,void*,int,int,int,int,double,double,int,void*,bool,const Similarity* = nullptr) { throw std::runtime_error("Metal unavailable"); }
inline const char* shiftHost(const void*,void*,int,int,int,int,int,double,double,int,bool,const Similarity* = nullptr) { throw std::runtime_error("Metal unavailable"); }
#endif
} }
