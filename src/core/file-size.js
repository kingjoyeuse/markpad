/** UTF-8 bytes are the saved size, not UTF-16 JS string length. */
export function utf8Bytes(text) {
  const s = String(text ?? '');
  const len = s.length;
  let bytes = 0;
  for (let i = 0; i < len; i++) {
    const c = s.charCodeAt(i);
    if (c < 0x80) {
      bytes += 1;
    } else if (c < 0x800) {
      bytes += 2;
    } else if (c >= 0xD800 && c <= 0xDBFF) {
      if (i + 1 < len) {
        const next = s.charCodeAt(i + 1);
        if (next >= 0xDC00 && next <= 0xDFFF) {
          bytes += 4;
          i++;
          continue;
        }
      }
      bytes += 3;
    } else {
      bytes += 3;
    }
  }
  return bytes;
}
export function formatBytes(bytes){
 const units=['B','KiB','MiB','GiB'];let value=Math.max(0,Number(bytes)||0),index=0;
 while(value>=1024&&index<units.length-1){value/=1024;index++;}
 return (index?value.toFixed(1):String(value))+' '+units[index];
}
