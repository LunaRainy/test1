"""把逻辑电平 CSV 转为逐帧 CSV。支持状态改变时记录或等间隔采样。
不推断 Sensor 模式。必须输入各通道的 0/1 状态，不能输入协议解码文本。
"""
import argparse
from bisect import bisect_left, bisect_right
import csv
import math
from pathlib import Path


def load(path, cols, scale, delimiter, low, falling):
    # 只保存边沿，长时间采样时无需把所有样本读进内存。
    edges = [[] for _ in cols[1:]]
    initial = prev = None
    last = -math.inf
    with path.open(encoding='utf-8-sig', newline='') as fp:
        for line, row in enumerate(csv.reader(fp, delimiter=delimiter), 1):
            if not row or not ''.join(row).strip():
                continue
            try:
                now = float(row[cols[0]])*scale
            except (ValueError, IndexError):
                if prev is None:
                    continue  # 表头
                raise ValueError(f'第 {line} 行时间无效')
            if not math.isfinite(now) or now < last:
                raise ValueError(f'第 {line} 行时间无效或倒退')
            last = now
            if max(cols) >= len(row) or any(row[i].strip() not in ('0','1') for i in cols[1:]):
                raise ValueError(f'第 {line} 行缺列或通道并非 0/1，请核对 --cols')
            state = [int(row[i]) for i in cols[1:]]
            state[0] ^= int(low)
            if len(state)==5:
                state[4] ^= int(falling)
            if prev is None:
                initial = state
            else:
                for j, (old, new) in enumerate(zip(prev, state)):
                    if old != new:
                        edges[j].append(now)
            prev = state
    if initial is None:
        raise ValueError('未发现数据，请检查编码、分隔符和列顺序')
    return initial, edges


def rows(initial, edges, radius):
    # 第一行电平只作为初始状态，不凭空构造上升沿。缺少下一帧标记的尾帧不计。
    rising = [x[initial[i]::2] for i, x in enumerate(edges)]
    falls = edges[0][1-initial[0]::2]
    sync, marks = rising[:2]
    if len(marks)<2:
        raise ValueError('至少需要两个完整 PA7 上升沿')
    mode, index, group = '', 0, 0
    for i, (a,b) in enumerate(zip(marks,marks[1:]),1):
        period = b-a
        if period <= 2*radius:
            raise ValueError('帧间距过小，请检查单位、PA7 或 --radius-us')
        def level(channel, t):
            return initial[channel] ^ (bisect_right(edges[channel], t) & 1)
        # 用帧中点读取 PB0/PB1，容忍电平转换器与探头间的微小传播时差。
        l, h = level(2,(a+b)/2), level(3,(a+b)/2)
        name = ('BASE','B','LOSS','BOTH')[2*l+h]
        if name != mode:
            index=0
            group += name == 'B'
            mode=name
        index+=1
        lo,hi = bisect_left(sync,a-radius),bisect_left(sync,b-radius)
        flags=[]
        if name=='BOTH':
            flags.append('MARK_CONFLICT')
        if name=='LOSS' and (hi>lo or level(0,(a+b)/2)):
            flags.append('ACTIVE_IN_LOSS')
        if name=='B' and hi==lo:
            flags.append('NO_PULSE_B')
        if hi-lo>1:
            flags.append('MULTIPLE_PULSES')
        width=offset=phase=count=''
        if hi-lo==1:
            t=sync[lo]
            offset=round(t-a,4)
            if abs(t-a)>radius:
                flags.append('EDGE_SKEW')
            j=bisect_right(falls,t)
            if j<len(falls):
                width=round(falls[j]-t,4)
                if falls[j]>b+radius:
                    flags.append('CROSSES_FRAME')
            else:
                flags.append('NO_END')
        # EOF 在以 PA7 为中心的 ±T/2 内配对。无/多 EOF 时绝不替用户选一个。
        # 对首个窗口可能缺少前半段的情况，需要查看原始记录的预触发长度。
        if len(rising)==5:
            eof=rising[4]
            x,y=bisect_left(eof,a-period/2),bisect_left(eof,a+period/2)
            count=y-x
            if count==1 and hi-lo==1:
                phase=round(eof[x]-sync[lo],4)
            if count!=1:
                flags.append('CHECK_EOF')
        yield [i,round(a,4),round(period,4),name,index,group if h else '',
               hi-lo,offset,width,count,phase,'|'.join(flags)]


def analyze(src,dst,cols,unit='s',delimiter=',',low=False,falling=False,radius=2.0):
    if src.resolve()==dst.resolve():
        raise ValueError('输入和输出文件必须不同')
    if len(cols) not in (5,6) or len(set(cols))!=len(cols) or min(cols)<0:
        raise ValueError('列号应为不重复的 5 或 6 个非负整数')
    if not 0<radius<500:
        raise ValueError('请检查 --radius-us')
    initial,edges=load(src,cols,{'s':1e6,'ms':1e3,'us':1,'ns':0.001}[unit],delimiter,low,falling)
    with dst.open('w',encoding='utf-8-sig',newline='') as f:
        out=csv.writer(f)
        out.writerow(['frame','marker_us','period_us','segment','slot','B_group',
                      'pulse_count','start_offset_us','width_us','EOF_count','EOF_minus_FSYNC_us','flags'])
        count,alerts=0,0
        for row in rows(initial,edges,radius):
            out.writerow(row)
            count+=1
            alerts+=bool(row[-1])
    print(f'{count} frames, {alerts} flagged. No Sensor verdict. {dst.name}')
    return count,alerts


if __name__=='__main__':
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('input',type=Path)
    ap.add_argument('output',type=Path)
    ap.add_argument('--cols',default='0,1,2,3,4',help='从零开始的时间,FSYNC,PA7,PB0,PB1[,EOF]列号')
    ap.add_argument('--unit',choices=['s','ms','us','ns'],default='s')
    ap.add_argument('--delimiter',choices=['comma','tab','semi'],default='comma')
    ap.add_argument('--low',action='store_true',help='FSYNC 低有效')
    ap.add_argument('--falling-eof',action='store_true')
    ap.add_argument('--radius-us',type=float,default=2.0,help='允许 FSYNC 相对 PA7 的提前量，默认 2 us')
    args=ap.parse_args()
    analyze(args.input,args.output,[int(x) for x in args.cols.split(',')],args.unit,
            {'comma':',','tab':'\t','semi':';'}[args.delimiter],args.low,args.falling_eof,args.radius_us)
