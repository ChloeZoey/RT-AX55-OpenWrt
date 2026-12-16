import sys,struct,os,fdt
src,out=sys.argv[1],sys.argv[2]
d=open(src,'rb').read()
i=0;n=0
while True:
    i=d.find(b'\xd0\x0d\xfe\xed',i)
    if i<0: break
    size=struct.unpack('>I',d[i+4:i+8])[0]; ver=struct.unpack('>I',d[i+20:i+24])[0]
    if 0x200<size<0x40000 and ver in (16,17):
        blob=d[i:i+size]
        try:
            t=fdt.parse_dtb(blob)
            model=t.get_property('model').value if t.exist_property('model') else '?'
            comp=t.get_property('compatible').data if t.exist_property('compatible') else '?'
            open(f'{out}/fdt_{n}_{i:x}.dtb','wb').write(blob); open(f'{out}/fdt_{n}_{i:x}.dts','w').write(t.to_dts())
            print(n,hex(i),size,model,comp); n+=1
        except Exception as e: print('bad',hex(i),e)
    i+=4
