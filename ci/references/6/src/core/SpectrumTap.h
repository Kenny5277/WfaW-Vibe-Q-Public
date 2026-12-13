#pragma once
#include <atomic>
#include <algorithm>
#include <cstdint>
#include <cmath>
#include <span>
#include <vector>
namespace wfaw::analysis {
struct TapFrame { float preL{},preR{},postL{},postR{}; std::uint64_t ticket{},stream{},sample{}; double rate{}; unsigned channels{}; };
// One audio producer, one worker consumer. Control owner changes demand only.
// configure only when producer stopped. Never reset shared indices.
template<std::size_t Capacity=32768> class TapRing {
 static_assert(Capacity>0 && (Capacity&(Capacity-1))==0);
 static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
public:
 TapRing():data(Capacity){}
 std::uint64_t captureTicket() const noexcept {return demand.load(std::memory_order_acquire);}
 std::uint64_t setCapture(bool on) noexcept {auto t=captureTicket(); if(bool(t&1)==on)return t; demand.store(++t,std::memory_order_release);return t;}
 void configure(double fs,unsigned ch) noexcept {rate=fs;channels=ch;stream=generation.fetch_add(1,std::memory_order_acq_rel)+1;seq=0;pending=0;}
 std::uint64_t currentStream() const noexcept {return generation.load(std::memory_order_acquire);}
 // Topology notifications can retire queued data without touching producer state.
 void invalidate() noexcept {generation.fetch_add(1,std::memory_order_acq_rel);}
 template<class S> void captureInput(const S* const* in,unsigned ch,std::size_t n,double fs) noexcept {
  if(!(captureTicket()&1))return;
  if(ch!=channels||rate!=fs||stream!=currentStream())configure(fs,ch);
  beginBlock(in,ch,n);
  if(!pending)return;
  write.store(start+pending,std::memory_order_release);pending=0;
 }
 // Reserve and copy pre-EQ, then publish paired post-EQ after unchanged DSP.
 template<class S> void beginBlock(const S* const* in,unsigned ch,std::size_t n,bool allowCapture=true) noexcept {
  pending=0;auto first=seq;seq+=n;auto t=captureTicket();
  if(!allowCapture||!(t&1)||!n||ch!=channels||(ch!=1&&ch!=2)||!(rate>0)||!std::isfinite(rate))return;
  auto w=write.load(std::memory_order_relaxed),r=read.load(std::memory_order_acquire);
  if(n>Capacity||n>Capacity-(w-r)){dropped.fetch_add(n,std::memory_order_relaxed);return;}
  start=w;pending=n;token=t;
  for(std::size_t i=0;i<n;++i){auto& f=data[(w+i)&(Capacity-1)];f.preL=toFloat(in[0][i]);f.preR=ch==2?toFloat(in[1][i]):0;f.ticket=t;f.stream=stream;f.sample=first+i;f.rate=rate;f.channels=ch;}
 }
 template<class S> void endBlock(const S* const* out,unsigned ch,std::size_t n) noexcept {
  auto count=pending;pending=0;if(!count||count!=n||channels!=ch||captureTicket()!=token)return;
  for(std::size_t i=0;i<n;++i){auto& f=data[(start+i)&(Capacity-1)];f.postL=toFloat(out[0][i]);f.postR=ch==2?toFloat(out[1][i]):0;}
  write.store(start+n,std::memory_order_release);
 }
 std::size_t pop(std::span<TapFrame> dest) noexcept {auto r=read.load(std::memory_order_relaxed),w=write.load(std::memory_order_acquire);auto n=std::min(dest.size(),std::size_t(w-r));for(std::size_t i=0;i<n;++i)dest[i]=data[(r+i)&(Capacity-1)];read.store(r+n,std::memory_order_release);return n;}
 std::uint64_t droppedSamples() const noexcept{return dropped.load(std::memory_order_relaxed);}
private:
 template<class S> static float toFloat(S x) noexcept {if constexpr(sizeof(S)>sizeof(float))return float(std::clamp(double(x),-1e12,1e12));else return float(x);}
 std::vector<TapFrame> data;
 alignas(64) std::atomic<std::uint64_t> write{0};
 alignas(64) std::atomic<std::uint64_t> read{0};
 alignas(64) std::atomic<std::uint64_t> demand{0},dropped{0},generation{0};
 std::uint64_t stream{},seq{},start{},token{};std::size_t pending{};double rate{};unsigned channels{};
};
}
