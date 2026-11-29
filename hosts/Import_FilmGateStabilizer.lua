-- Resolve Fusion page: Workspace > Scripts > Comp.
-- Adds an unconnected FilmGate Stabilizer shift at the analyzed source resolution:
-- uses FilmGateStabilizerShift.fuse if installed, otherwise a native Transform (Lanczos).
local c = comp or fusion:GetCurrentComp()
if not c then error('Open a Fusion composition first') end
local answer = c:AskUser('Import FilmGate Stabilizer', {
 { 'Setting', Name = 'FilmGateStabilizer.setting', 'FileBrowse', Default = '', Save = false },
})
if not answer then return end
local s = bmd.readfile(answer.Setting)
local prefix = nil
if s and s.Tools then
 if s.Tools.FilmGateStabilizerX and s.Tools.FilmGateStabilizerY then
  prefix = 'FilmGateStabilizer'
 elseif s.Tools.GateLockX and s.Tools.GateLockY then
  prefix = 'GateLock'
 end
end
if not prefix then
 error('Select a FilmGate Stabilizer setting file')
end
local xSpline = s.Tools[prefix .. 'X']
local ySpline = s.Tools[prefix .. 'Y']
local first, last
for frame in pairs(xSpline.KeyFrames) do
 first, last = math.min(first or frame, frame), math.max(last or frame, frame)
end
local attrs = c:GetAttrs()
if attrs.COMPN_GlobalEnd - attrs.COMPN_GlobalStart ~= last - first then
 error('Comp covers ' .. (attrs.COMPN_GlobalEnd - attrs.COMPN_GlobalStart + 1) .. ' source frames but the analysis has '
  .. (last - first + 1) .. '. Analyze the same media range as the timeline clip.')
end
local offset = attrs.COMPN_GlobalStart - first
c:StartUndo('Import FilmGate Stabilizer')
c:Lock()
local node
local ok, err = pcall(function()
 node = c:AddTool('Fuse.FilmGateStabilizerShift')
 if node then
  node:SetAttrs({ TOOLS_Name = 'FilmGateStabilizer' })
 else
  node = c:AddTool('Transform')
  node:SetAttrs({ TOOLS_Name = 'FilmGateStabilizer' })
  local filter = 8
  local tool = s.Tools[prefix]
  if tool and tool.Inputs and tool.Inputs.FilterMethod and tool.Inputs.FilterMethod.Value then
   filter = tool.Inputs.FilterMethod.Value
  end
  node:SetInput('FilterMethod', filter)
  node:SetInput('Edges', 0)
 end
 if not node:AddModifier('Center', 'XYPath') then error('Cannot animate Center') end
 for frame, key in pairs(xSpline.KeyFrames) do
  node.Center[frame + offset] = { key[1], ySpline.KeyFrames[frame][1] }
 end
end)
c:Unlock()
c:EndUndo(ok)
if not ok then error(err) end
print('FilmGate Stabilizer imported as ' .. node.ID .. '. Match source dimensions and frame numbers; review bypassed frames in review.txt.')
