"""Build a local test fixture from the decoded pause landing screen."""
from pathlib import Path
import struct
import sys
import xml.etree.ElementTree as ET


def encode(node):
    text = (node.text or '').strip().encode()
    return struct.pack('<II', len(node), len(text)) + text + b''.join(map(encode, node))


if __name__ == '__main__':
    source, output = map(Path, sys.argv[1:])
    screen = ET.parse(source).getroot()[0]
    nav = next(x for x in screen.iter() if x.findtext('Name') == 'STACK_Navigation_Root_Index')
    rows = nav.find('Children')
    if len(rows) != 7 or rows[5].findtext('.//FlowOp/Link') != 'to_settings':
        raise ValueError('expected unmodified 1.0.2.1 landing screen')
    output.write_bytes(encode(screen))
    print('Original sidebar: Settings is last; Custom Radio Settings absent.')
