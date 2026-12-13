"""Independent SciPy tests of BS.1770 K-weighted vs raw matching.
Synthetic audio only. 48k, 8 sec, 6 sec warm and final 2 sec measure.
"""
import numpy as np
from scipy import signal
import csv
import sys
from pathlib import Path
fs=48000; n=8*fs;t=np.arange(n)/fs
rng=np.random.default_rng(20261129)
k_sos=np.array([[1.53512485958697,-2.69169618940638,1.19839281085285,1,-1.69065929318241,.73248077421585],[1,-2,1,1,-1.99004745483398,.99007225036621]])
def band(lo,hi):
    z=signal.sosfilt(signal.butter(2,[lo,hi],fs=fs,btype='bandpass',output='sos'),rng.normal(size=n));return z/np.std(z)
def env(rate):return .55+.45*np.sin(2*np.pi*rate*t)**2
kick=np.sin(2*np.pi*(60*t+1.5*np.sin(2*np.pi*2*t)))*np.exp(-7*(t%.5))*2
bass=(np.sin(2*np.pi*55*t)+.45*np.sin(2*np.pi*110*t)+.2*np.sin(2*np.pi*165*t))*env(2)
mid=band(250,2200)*env(2.7);bright=band(2200,12000)*env(4.1);low=band(40,180)*env(1.7)
fixtures={'bass-heavy mix': 1.3*bass+kick+.28*mid+.12*bright,'balanced mix':.6*bass+.7*kick+.7*mid+.35*bright,'voice-like':.12*low+1.0*mid+.18*bright,'percussion-like':kick+.4*low+.4*mid+.45*bright,'sub-heavy':2.0*np.sin(2*np.pi*30*t)*env(.5)+.2*mid+.08*bright}
def design(f,g,q):
    # Independently express the existing Bell as analog polynomial and use scipy bilinear.
    a=10**(g/40); wp=2*fs*np.tan(np.pi*f/fs)
    return signal.bilinear([1,wp*a/q,wp*wp],[1,wp/(a*q),wp*wp],fs=fs)
def db(a,b):return 10*np.log10(a/b)
def pow2(x):return np.mean(x*x)
# Estimate based on Hann FFT with same frames for both raw/weighted predictions;
# compare to time-domain calculation, same time interval but tapered vs rectangular windows.
N=32768; hop=N//4;window=signal.windows.hann(N,sym=False)
fr=np.fft.rfftfreq(N,1/fs);_,kw=signal.sosfreqz(k_sos,worN=fr,fs=fs);kw=abs(kw)**2
pweight=np.full(len(fr),2.);pweight[[0,-1]]=1
rows=[]
for name,x in fixtures.items():
    x=x*.6/np.max(np.abs(x));xk=signal.sosfilt(k_sos,x)
    xx=x[-2*fs:];xkk=xk[-2*fs:]
    power=np.mean([abs(np.fft.rfft(xx[j:j+N]*window))**2 for j in range(0,len(xx)-N+1,hop)],axis=0)*pweight
    for f,g,q in [(100,-12,1),(100,12,1),(3000,-6,1),(3000,6,1),(30,-12,6)]:
        b,a=design(f,g,q); y=signal.lfilter(b,a,x);yk=signal.sosfilt(k_sos,y);yy=y[-2*fs:];ykk=yk[-2*fs:]
        u=db(pow2(xx),pow2(yy));k=db(pow2(xkk),pow2(ykk));_,h=signal.freqz(b,a,worN=fr,fs=fs);h=abs(h)**2
        uk=db(sum(power),sum(power*h));kk=db(sum(power*kw),sum(power*kw*h))
        rows.append([name,f,g,q,u,k,u-k,uk,kk,kk-k])
path=Path(sys.argv[1])
with path.open('w',newline='') as f:
    w=csv.writer(f);w.writerow(['fixture','Hz','gain_dB','Q','raw_replay_dB','K_replay_dB','K_residual_after_raw_dB','raw_FFT_dB','K_FFT_dB','K_FFT_minus_replay_dB']);w.writerows(rows)
for r in rows:
    if r[1]==100 and r[2]==-12:print(f'{r[0]}: raw={r[4]:+.3f} K={r[5]:+.3f} residual={r[6]:+.3f} dB')
print('cases=',len(rows),'max FFT-vs-replay difference=',max(abs(r[-1]) for r in rows),'dB (different temporal windows, not numerical error)')
assert all(np.isfinite(r[4:]).all() for r in rows)
# standard's absolute calibration on a settled full-scale sine
cal=signal.sosfilt(k_sos,np.sin(2*np.pi*997*t))[-fs:]
assert abs(-.691+10*np.log10(pow2(cal))+3.01)<.002
print('PASS')
