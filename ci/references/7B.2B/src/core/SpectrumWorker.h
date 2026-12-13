#pragma once
#include "SpectrumAnalyzer.h"
#include <chrono>
#include <mutex>
#include <thread>
namespace wfaw::analysis {
// Editor/control owned. Exactly one worker may consume a ring at a time.
// Never create/destroy or call readLatest on the audio thread.
class SpectrumWorker {
public:
 using Analyzer=SpectrumAnalyzer<>;
 struct Display {std::array<double,Analyzer::bins> pre{},post{};double rate{};std::uint64_t ticket{},stream{},serial{},endSample{};bool valid=false;};
 explicit SpectrumWorker(TapRing<>& source,bool analyzePost=true):ring(source),analyzer(analyzePost) {
  token=ring.setCapture(true);
  try {thread=std::jthread([this](std::stop_token stop){run(stop);});}
  catch(...){ring.setCapture(false);throw;}
 }
 ~SpectrumWorker(){ring.setCapture(false);thread.request_stop();if(thread.joinable())thread.join();}
 SpectrumWorker(const SpectrumWorker&)=delete;SpectrumWorker& operator=(const SpectrumWorker&)=delete;
 // UI may retain prior frame if lock unavailable. No audio-thread access.
 bool readLatest(Display& dest){std::unique_lock lock(mutex,std::try_to_lock);if(!lock)return false;dest=display;if(dest.stream!=ring.currentStream()||dest.ticket!=ring.captureTicket())dest.valid=false;return true;}
private:
 void publish(){const auto& s=analyzer.snapshot();std::lock_guard lock(mutex);display.valid=s.valid;display.ticket=token;if(s.valid){display.pre=s.pre;display.post=s.post;display.rate=s.rate;display.stream=s.stream;display.serial=s.serial;display.endSample=s.endSample;}}
 void run(std::stop_token stop){using clock=std::chrono::steady_clock;auto last=clock::now();bool receiving=false;auto generation=ring.currentStream();std::array<TapFrame,1024> chunk{};
  while(!stop.stop_requested()){
   auto current=ring.currentStream();bool changed=false;if(current!=generation){generation=current;analyzer.reset();receiving=false;changed=true;}
   auto n=ring.pop(chunk);bool gotData=false;
   for(std::size_t i=0;i<n;++i){if(chunk[i].ticket!=token||chunk[i].stream!=generation)continue;gotData=true;bool was=analyzer.snapshot().valid;bool fresh=analyzer.feed(chunk[i]);changed|=fresh||(was&&!analyzer.snapshot().valid);}
   if(gotData){receiving=true;last=clock::now();}
   if(changed)publish();
   if(clock::now()-last>std::chrono::milliseconds(350)&&receiving){receiving=false;analyzer.reset();publish();}
   if(!n)std::this_thread::sleep_for(std::chrono::milliseconds(4));
  }
 }
 TapRing<>& ring;std::uint64_t token{};Analyzer analyzer;std::mutex mutex;Display display;std::jthread thread;
};
}
