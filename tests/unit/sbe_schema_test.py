#!/usr/bin/env python3
"""Проверяет layout по официальному XML, а не по устаревшим примерам."""
import sys
import xml.etree.ElementTree as ET

root = ET.parse(sys.argv[1]).getroot()
assert root.attrib['id'] == '1' and root.attrib['version'] == '5'
assert root.attrib['byteOrder'] == 'littleEndian'
primitive = dict(char=1, uint8=1, int8=1, uint16=2, int16=2,
                 uint32=4, int32=4, uint64=8, int64=8, float=4, double=8)
types = {t.attrib['name']: t for t in root.find('types')}

def size(t):
    if t in primitive:
        return primitive[t]
    e = types[t]
    if e.tag == 'enum':
        return size(e.attrib['encodingType'])
    if e.tag == 'type':
        return size(e.attrib['primitiveType']) * int(e.attrib.get('length', '1'))
    raise ValueError(f'Unsupported fixed type: {t}')

def fields(e):
    return sum(size(f.attrib['type']) for f in e.findall('field'))

assert [size(t.attrib['primitiveType']) for t in types['messageHeader']] == [2, 2, 2, 2]
assert [t.attrib['name'] for t in types['messageHeader']] == ['blockLength','templateId','schemaId','version']
assert [size(t.attrib['primitiveType']) for t in types['groupSize16Encoding']] == [2, 2]
assert types['varString8'][0].attrib['primitiveType'] == 'uint8'
actual = {}
for msg in root.findall('{http://fixprotocol.io/2016/sbe}message'):
    groups = msg.findall('group')
    assert all(g.attrib['dimensionType'] == 'groupSize16Encoding' for g in groups)
    data = msg.findall('data')
    assert len(data) == 1 and data[0].attrib['type'] == 'varString8' and data[0].attrib['name'] == 'symbol'
    actual[int(msg.attrib['id'])] = (fields(msg), [fields(g) for g in groups])
assert actual == {1001:(40,[16,16]),1002:(64,[]),1003:(16,[40])}, actual
print('Bitget SBE schema v5 layout verified')
