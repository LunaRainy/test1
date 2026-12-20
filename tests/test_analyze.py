"""合成边沿测试，并非实物采集。生成两种极性及有意缺脉冲的短记录。"""
import csv
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from analyze import analyze


def test(folder,low,broken):
    src=folder/'synthetic.csv'
    dst=folder/'frames.csv'
    changes=[(-20000,0,0)]
    for i,w in enumerate([1500,1500,0,0,900,900,900,1500]):
        t=i*33333
        lost,b=2<=i<=3,4<=i<=6
        changes.extend([(t,1,1),(t+10,1,0),(t,2,int(lost)),(t,3,int(b)),
                        (t-3,4,1),(t+2,4,0)])
        if w and not (broken and i==5):
            changes.extend([(t,0,1),(t+w,0,0)])
    state=[0]*5
    with src.open('w',newline='') as file:
        out=csv.writer(file)
        out.writerow(['Time[s]','D0','D1','D2','D3','D4'])
        for t,k,val in sorted(changes):
            state[k]=val
            out.writerow([t/1e6,state[0]^low,*state[1:4],state[4]^low])
    assert analyze(src,dst,list(range(6)),low=low,falling=low)==(7,int(broken))
    with dst.open(encoding='utf-8-sig') as file:
        rows=list(csv.DictReader(file))
        assert [r['segment'] for r in rows]==['BASE']*2+['LOSS']*2+['B']*3
        assert rows[-1]['slot']=='3' and float(rows[-1]['width_us'])==900
        assert float(rows[-1]['EOF_minus_FSYNC_us'])==-3
        if broken:
            assert rows[5]['flags']=='NO_PULSE_B'


with TemporaryDirectory() as folder:
    for low in (0,1):
        for broken in (0,1):
            test(Path(folder),low,broken)
print('PASS CSV high/low polarity, signed EOF timing, detection of missing recovery pulse')
