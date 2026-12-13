#include "TapeQualification.h"

// Isolate the protected core's types from the current revision in the same process.
#define wfaw wfaw_phase7b1
#define Fixture ProtectedFixture
#include "TapeQualificationEngine.h"
#undef Fixture
#undef wfaw

namespace qualification {
template<class T> Engine<T>* protectedEngine()
{
    return new ProtectedFixture<T,wfaw_phase7b1::saturation::Bank<T>>();
}
template Engine<float>* protectedEngine<float>();
template Engine<double>* protectedEngine<double>();
}
