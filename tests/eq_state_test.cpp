#include "EqState.h"
#include "ParameterMapping.h"
#include <iostream>
#include <stdexcept>
#include <random>
#include <string>
using namespace wfaw;
void check(bool b,const char* msg){if(!b)throw std::runtime_error(msg);}
int main(){try{
    for(bool bypass:{false,true}){
        auto t=state::decode(encodeBypass(bypass));check(t&&t->eq.bypass==bypass&&t->outputGainDb==0,"v1 bypass and gain");
        for(auto& b:t->eq.bands)check(!b.present&&b.enabled&&dsp::sameSpec(b.spec,{}),"v1 defaults");
    }
    state::Targets def{};auto golden=state::encode(def);check(bool(golden),"encode default");
    // Independent fixed wire bytes: 1000.0=0x408f400000000000, 1.0=0x3ff0000000000000.
    const std::array<std::uint8_t,27> slot{0,1,0, 0,0,0,0,0,64,143,64, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,240,63};
    check(golden->size()==696&&(*golden)[4]==5&&(*golden)[5]==0,"golden header");
    for(unsigned i=0;i<24;++i)for(unsigned j=0;j<27;++j)check((*golden)[6+i*27+j]==slot[j],"golden slot");
    check(std::all_of(golden->begin()+654,golden->end(),[](auto b){return b==0;}),"golden unity gain");
    std::array<std::uint8_t,654> legacy{'W','V','Q','S',2,1};
    for(unsigned i=0;i<24;++i)std::copy(slot.begin(),slot.end(),legacy.begin()+6+i*27);
    const auto migrated=state::decode(legacy);
    check(migrated&&migrated->eq.bypass&&migrated->outputGainDb==0&&!migrated->autoGain,"schema 2 migration");
    auto manual=*golden;manual[4]=3;state::putDouble(manual,state::schema2Size,6);
    const auto previous=state::decode(std::span(manual.data(),state::schema3Size));
    check(previous&&previous->outputGainDb==6&&!previous->autoGain&&!previous->held.valid,"schema 3 migration");
    auto enabled=def;enabled.autoGain=true;enabled.held={-12,true,true};
    auto encoded=state::encode(enabled);check(encoded.has_value(),"schema 5 encode");
    const auto recalled=state::decode(*encoded);
    check(recalled&&recalled->autoGain&&recalled->held.valid&&recalled->held.limited&&recalled->held.db==-12,
          "schema 5 scalar held recall");
    auto schema4=*encoded;schema4[4]=4;
    const auto v4=state::decode(std::span(schema4.data(),state::schema4Size));
    check(v4&&v4->held.valid&&v4->held.db==-12&&v4->eq.bands[23].placement==routing::Placement::stereo,
          "schema 4 held recall and appended placement migration");
    enabled.eq.bands[23]={true,true,{dsp::FilterShape::bell,1000,6,1},routing::Placement::side};
    check(!state::encode(enabled),"reject routed correction without layout");
    enabled.held.channels=2;
    auto routed=state::encode(enabled);
    check(routed&&(*routed)[state::schema4Size+23]==4&&(*routed)[state::heldLayoutOffset]==2
          &&state::decode(*routed)->held.channels==2,"routed raw bytes and held recall");
    (*routed)[state::heldLayoutOffset]=0;
    check(!state::decode(*routed),"invalid routed layout byte");
    for(unsigned flags:{2u,3u,5u,8u,255u}){
        auto malformed=*encoded;malformed[state::schema3Size]=static_cast<std::uint8_t>(flags);
        if(flags==3u) state::putDouble(malformed,state::schema3Size+1,13);
        check(!state::decode(malformed),"invalid auto state flags or value");
    }
    auto corruptLegacy=legacy;corruptLegacy[8]=255;
    check(!state::decode(corruptLegacy),"schema 2 rejects invalid band");
    std::mt19937_64 rng(721);std::uniform_real_distribution<double> u(0,1);
    for(int n=0;n<2000;++n){state::Targets t{};t.eq.bypass=rng()%2;t.outputGainDb=*mapping::gain.fromNormalized(u(rng));
        for(auto& b:t.eq.bands){b.present=rng()%2;b.enabled=rng()%2;b.spec={static_cast<dsp::FilterShape>(rng()%5),*mapping::frequency.fromNormalized(u(rng)),*mapping::gain.fromNormalized(u(rng)),*mapping::q.fromNormalized(u(rng))};b.placement=static_cast<routing::Placement>(rng()%5);}
        auto e=state::encode(t);check(bool(e),"encode random");auto d=state::decode(*e);check(d&&d->eq.bypass==t.eq.bypass&&d->outputGainDb==t.outputGainDb,"decode random");
        for(unsigned i=0;i<24;++i)check(dsp::sameTarget(d->eq.bands[i],t.eq.bands[i]),"physical values roundtrip");
        check(state::encode(*d)==e,"byte roundtrip");
    }
    for(std::size_t size=0;size<golden->size();++size)check(!state::decode(std::span(golden->data(),size)),"truncation");
    auto bad=*golden;for(unsigned p:{0u,1u,2u,3u,4u,5u,6u,7u,8u,627u,628u,629u,671u,694u,695u}){bad=*golden;bad[p]=255;check(!state::decode(bad),"invalid header/flag/shape/placement");}
    for(auto p:{9u,17u,25u,630u,638u,646u})for(auto v:{std::numeric_limits<double>::quiet_NaN(),std::numeric_limits<double>::infinity(),-100000.,100000.}){bad=*golden;state::putDouble(bad,p,v);check(!state::decode(bad),"invalid physical values");}
    std::array<std::uint8_t,state::stateSize+1> extra{};std::copy(golden->begin(),golden->end(),extra.begin());check(!state::decode(extra),"trailing bytes");
    for(auto v:{std::numeric_limits<double>::quiet_NaN(),std::numeric_limits<double>::infinity(),-30.01,30.01}){
        bad=*golden;state::putDouble(bad,state::schema2Size,v);check(!state::decode(bad),"invalid serialized output gain");
        auto invalid=def;invalid.outputGainDb=v;check(!state::encode(invalid),"invalid output gain encode");
    }
    def.eq.bands[23].spec.frequencyHz=0;check(!state::encode(def),"invalid encode");
    for(auto range:{mapping::frequency,mapping::gain,mapping::q}){
        check(range.fromNormalized(0)==range.lo&&range.fromNormalized(1)==range.hi,"endpoints");
        double prior=range.lo;
        for(int i=0;i<=10000;++i){double n=i/10000.;auto x=range.fromNormalized(n);check(x&&*x>=prior,"monotonic");prior=*x;auto back=range.toNormalized(*x);check(back&&std::abs(*back-n)<1e-14,"normalized roundtrip");}
        check(!range.fromNormalized(-1)&&!range.fromNormalized(2)&&!range.fromNormalized(NAN)&&!range.toNormalized(INFINITY),"invalid mappings");
    }
    check(std::abs(*mapping::frequency.fromNormalized(.5)-std::sqrt(300000.))<1e-12,"geometric midpoint");
    std::cout<<"PASS: v1/v2/v3/v4 migration, schema 5 golden 696 bytes, 2000 states / 48000 band roundtrips, malformed state, 30003 normalization roundtrips\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
