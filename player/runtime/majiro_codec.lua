-- Bounded data-only snapshots. Shared array/table identities are preserved.
-- No Lua bytecode or executable expressions are written to or read from saves.
local M={}
local LIMIT=32*1024*1024
local HEX,UNHEX={},{}
for byte=0,255 do
  local character=string.char(byte);local encoded=string.format('%02x',byte)
  HEX[character]=encoded;UNHEX[encoded]=character
end
function M.clone(value,memo,depth)
  local kind=type(value)
  if kind=='function'then return nil end
  if kind~='table'then return value end
  memo=memo or {};depth=(depth or 0)+1
  assert(depth<=256,'snapshot nesting limit')
  if memo[value]then return memo[value]end
  local out={};memo[value]=out
  for k,v in pairs(value)do
    -- Most checkpoint entries are scalar marks. Only nested tables need
    -- recursion and the shared identity map.
    local key_type,value_type=type(k),type(v)
    if key_type~='function'and value_type~='function'then
      local key=key_type=='table'and M.clone(k,memo,depth)or k
      out[key]=value_type=='table'and M.clone(v,memo,depth)or v
    end
  end
  return out
end
-- An index owner may cache its immutable last field across profile-only
-- commits. MJS1 numbers tables in traversal order. Reuse requires the same
-- starting number and no references from the suffix back into the prefix.
function M.encode(root,tail)
  local out={'MJS1\n'};local seen={};local count,bytes=0,5
  local tail_start,prefix_tables
  local function append(text)
    bytes=bytes+#text;assert(bytes<=LIMIT,'snapshot byte limit')
    out[#out+1]=text
  end
  local function write(value,depth)
    assert(depth<=256,'snapshot nesting limit')
    local kind=type(value)
    if value==nil then append('Z\n')
    elseif kind=='boolean'then append(value and'B1\n'or'B0\n')
    elseif kind=='number'then
      if value~=value then append('Fnan\n')
      elseif value==math.huge then append('F+inf\n')
      elseif value==-math.huge then append('F-inf\n')
      elseif value==0 and 1/value==-math.huge then append('F-0\n')
      else append('N'..string.format('%.17g',value)..'\n')end
    elseif kind=='string'then
      append('S'..#value..'\n')
      append((value:gsub('.',HEX)))
    elseif kind=='table'then
      if seen[value]then
        if tail_start and seen[value]<=prefix_tables then tail_start=nil end
        append('R'..seen[value]..'\n');return
      end
      count=count+1;assert(count<=200000,'snapshot object limit');seen[value]=count
      local keys={}
      for k in pairs(value)do
        assert(type(k)=='string'or type(k)=='number'or type(k)=='boolean','snapshot key type')
        keys[#keys+1]=k
      end
      table.sort(keys,function(a,b)
        local ta,tb=type(a),type(b)
        if ta~=tb then return ta<tb end
        if ta=='boolean'then return a==false and b==true end
        return a<b
      end)
      append('T'..count..','..#keys..'\n')
      for i,k in ipairs(keys)do
        write(k,depth+1)
        if tail and depth==0 and i==#keys and k==tail.key then
          if tail.data and tail.prefix_tables==count and rawequal(tail.value,value[k])then
            append(tail.data)
            return
          end
          tail.data,tail.value,tail.prefix_tables=nil,nil,nil
          tail_start,prefix_tables=bytes+1,count
        end
        write(value[k],depth+1)
      end
    else error('unsupported snapshot type: '..kind)end
  end
  write(root,0)
  local encoded=table.concat(out)
  -- Keep at most one bounded suffix. Tiny catalogs cost little to encode.
  local length=tail_start and #encoded-tail_start+1
  if length and length>=4096 and length<=2*1024*1024 then
    tail.data=encoded:sub(tail_start)
    tail.prefix_tables=prefix_tables
    tail.value=root[tail.key]
  end
  return encoded
end
function M.decode(data)
  assert(type(data)=='string'and #data<=LIMIT and data:sub(1,5)=='MJS1\n','invalid snapshot header')
  local position,objects,count=6,{},0
  local function line()
    local ending=data:find('\n',position,true)
    assert(ending and ending-position<100,'invalid snapshot token')
    local value=data:sub(position,ending-1);position=ending+1;return value
  end
  local function read(depth)
    assert(depth<=256,'snapshot nesting limit')
    local token=line();local kind,body=token:sub(1,1),token:sub(2)
    if kind=='Z'then assert(body=='');return nil
    elseif kind=='B'then assert(body=='0'or body=='1');return body=='1'
    elseif kind=='N'then
      local n=tonumber(body)
      assert(n and n==n and n~=math.huge and n~=-math.huge,'invalid snapshot number');return n
    elseif kind=='F'then
      if body=='nan'then return 0/0
      elseif body=='+inf'then return math.huge
      elseif body=='-inf'then return -math.huge
      elseif body=='-0'then return -1/math.huge end
      error('invalid snapshot special number')
    elseif kind=='S'then
      local length=tonumber(body)
      assert(length and length>=0 and length%1==0 and length*2<=#data-position+1,'invalid snapshot string')
      local hex=data:sub(position,position+length*2-1);position=position+length*2
      assert(not hex:find('[^0-9a-f]'),'invalid snapshot string encoding')
      return(hex:gsub('..',UNHEX))
    elseif kind=='R'then
      local id=tonumber(body);assert(id and objects[id],'invalid snapshot reference');return objects[id]
    elseif kind=='T'then
      local id,length=body:match('^(%d+),(%d+)$');id,length=tonumber(id),tonumber(length)
      count=count+1
      assert(id==count and count<=200000 and length<=200000,'invalid snapshot object')
      local result={};objects[id]=result
      for _=1,length do
        local key=read(depth+1)
        assert(type(key)=='string'or type(key)=='number'or type(key)=='boolean','invalid snapshot key')
        assert(type(key)~='number'or key==key,'invalid snapshot NaN key')
        assert(result[key]==nil,'duplicate snapshot key')
        result[key]=read(depth+1)
      end
      return result
    end
    error('unknown snapshot token')
  end
  local root=read(0);assert(position==#data+1,'trailing snapshot data');return root
end
return M
