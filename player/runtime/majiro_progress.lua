-- Sparse per-script bitmaps. Runtime callers keep the established tables;
-- only the persistent representation changes. Unusual legacy values survive.
local M={}
function M.pack(progress)
  local result={format='MajiroProgressBits',schema=1,other={},bits={},extra={}}
  for field,value in pairs(progress)do
    if field~='read'and field~='lines'then result.other[field]=value
    else
      local scripts,extra={},{};result.bits[field]=scripts;result.extra[field]=extra
      for key,flag in pairs(value)do
        local prefix,position
        if type(key)=='string'then prefix,position=key:match('^(.*):(%d+)$')end
        position=tonumber(position)
        if flag==true and position and position<=2147483647 and tostring(position)==key:match(':(%d+)$')then
          local blocks=scripts[prefix]or{};scripts[prefix]=blocks
          local block=math.floor(position/256);local bytes=blocks[block]or{};blocks[block]=bytes
          local byte=math.floor(position%256/8)+1;local bit=2^(position%8)
          bytes[byte]=(bytes[byte]or 0)+bit
        else extra[key]=flag end
      end
      for _,blocks in pairs(scripts)do
        for block,bytes in pairs(blocks)do
          local text={};for i=1,32 do text[i]=string.char(bytes[i]or 0)end
          blocks[block]=table.concat(text)
        end
      end
    end
  end
  return result
end
function M.unpack(value)
  if value.format~='MajiroProgressBits'then return value end
  assert(value.schema==1 and type(value.other)=='table'and type(value.bits)=='table','invalid progress bitmap')
  local result={};for field,data in pairs(value.other)do result[field]=data end
  for field,scripts in pairs(value.bits)do
    assert(field=='read'or field=='lines','invalid progress field')
    local out={};result[field]=out
    for key,flag in pairs(value.extra[field]or{})do out[key]=flag end
    for prefix,blocks in pairs(scripts)do
      assert(type(prefix)=='string','invalid progress script')
      for block,bytes in pairs(blocks)do
        assert(type(block)=='number'and block>=0 and block%1==0 and block<=8388607 and
          type(bytes)=='string'and #bytes==32,'invalid progress block')
        for byte=1,32 do
          local bits=bytes:byte(byte)
          for bit=0,7 do if math.floor(bits/2^bit)%2==1 then
            out[prefix..':'..(block*256+(byte-1)*8+bit)]=true
          end end
        end
      end
    end
  end
  return result
end
return M
