#!/bin/bash
# Run after applying the Mechanics and Actor Actions incremental integration hunks.
set -eu
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
PYTHONPATH=scripts/pencil python3 -B - "$tmp" "$@" <<'PY'
from pathlib import Path
import json, sys, re
from tablet_actor_actions import actor_script
from tablet_mechanics import mechanics
out=Path(sys.argv[1])
v='a'*64
def save(name,value):
    (out/name).write_text(json.dumps(value))
source="""%SpriteJumpTable(A,B)
A:
 %ShowSolicitedMessage($142)
 %GotoAction(1)
B:
 %GotoAction(7)
"""
def facts(src):
    return actor_script(7,'Sprites/NPCs/bean_vendor.asm',src)
events=facts(source)['events']
assert events[0]['value']==322 and events[1]['target']=='B' and events[2]['target'] is None
assert facts(source+'%SpriteJumpTable(C,D)')['events'][1]['target'] is None
dialogue=dict(kind='dialogue',id=0,variant=0,version=v,dialogueRevision=v,
              messages=[dict(id=322,bank='ROM',text='Buy?')],
              chestLinks=[dict(room=287,index=0,name='Reward',item=41)],
              spriteLinks=[dict(sprite=7,message=322,name='bean_vendor')])
if len(sys.argv)>2:
    dialogue=json.loads((Path(sys.argv[2])/'dialogue.json').read_text())
    v=dialogue['version']
    assert any(r['sprite']==7 and r['message']==322 and r['name']=='bean_vendor' for r in dialogue['spriteLinks'])
    assert any(r['id']==322 and '100 Rupees' in r['text'] for r in dialogue['messages'])
if len(sys.argv)>3:
    project=Path(sys.argv[3])
    ids=(project/'Sprites/sprite_registry_ids.asm').read_text()
    assert re.search(r'(?m)^Sprite_BeanVendor\s*=\s*\$07\b',ids)
    raw=(project/'Sprites/NPCs/bean_vendor.asm').read_text()
    source='\n'.join(line.partition(';')[0] for line in raw.splitlines())
    assert re.search(r'(?m)^!SPRID\s*=\s*Sprite_BeanVendor\s*$',source)
    events=facts(source)['events']
    assert any(e['state']=='BeanVendor' and e.get('value')==322 for e in events)
    assert any(e['state']=='BeanVendor' and e.get('target')=='BeanVendor_SpawnMagicBean' for e in events)
    print('PASS named source and dialogue $07 BeanVendor → $142, action 2 → BeanVendor_SpawnMagicBean')
dialogue['actorScripts']=[facts(source)]
save('dialogue.json',dialogue)
actors=[dict(sprite=7,name='Twin',x=1,y=2)]*2
info=dict(room_id=287,doors=[],properties={},sprites=[dict(index=i,coordinate_space='room_tile16',subtype=0,layer=1,key_drop=i) for i in range(2)])
room=dict(kind='room',id=287,variant=-1,version=v,image='AQ==',slots=[],entrances=[],objects=[],blockset=1,
          actors=actors,mechanics=mechanics(info))
save('actors.json',room)
info['sprites'][1]['index']=0
assert mechanics(info)['flags'] is None
PY
{
  echo 'import Foundation'
  sed -n '/^struct TabletLibraryKey:/,/^}/p; /^struct TabletLibraryData:/,/^}/p' src/ios/iOS/TabletProjectLibrary.swift
  sed '/^#if canImport(SwiftUI)/,$d' src/ios/iOS/TabletRoomMechanics.swift
  sed '/^#if canImport(SwiftUI)/,$d' src/ios/iOS/TabletRoomSystems.swift
  sed '/^#if os(iOS)/,$d' src/ios/iOS/TabletActorActions.swift
  cat <<'SWIFT'
typealias Plan = TabletActorPlan
typealias Draft = TabletMechanicsDraft
let root=URL(fileURLWithPath:CommandLine.arguments[1])
func read(_ file:String) throws -> TabletLibraryData {
  try JSONDecoder().decode(TabletLibraryData.self,from:Data(contentsOf:root.appendingPathComponent(file)))
}
func reject(_ body:() throws -> Void) {
  do { try body(); fatalError("Invalid control accepted") } catch {}
}
let data=try read("dialogue.json"), room=try read("actors.json")
let original=try Draft(room:room,dialogue:data)
var draft=original
let a=draft.positions![0], b=draft.positions![1]
reject { try draft.setDrop(1,expected:a,value:2) }
reject { try draft.setDrop(1,expected:b,value:3) }
try draft.setDrop(1,expected:b,value:2)
try draft.copyActor(1,x:4,y:4)
try draft.move(1,x:12)
try draft.configure(1,subtype:2)
precondition(draft.positions!.map { $0.flags!.drop } == [0,2,0])
precondition(draft.positions![2].flags!.layer==1 && draft.positions![2].origin==nil)
try draft.setDrop(2,expected:draft.positions![2],value:1)
try draft.setDrop(1,expected:draft.positions![1],value:0)
reject { try draft.remove(1) }
try draft.remove(0)
let url=root.appendingPathComponent("placement.json")
let bytes=try draft.save(url,baseline:nil)
let reopened=try original.reopen(Draft.read(url),dialogue:data)
precondition(draft==reopened && reopened.positions![0].origin==1)
reject { _ = try draft.save(url,baseline:nil) }
var invalid=try JSONSerialization.jsonObject(with:bytes) as! [String:Any]
var positions=invalid["positions"] as! [[String:Any]]
positions[0]["flags"]=["subtype":0,"layer":1,"drop":9]
invalid["positions"]=positions
reject { _ = try original.reopen(JSONSerialization.data(withJSONObject:invalid),dialogue:data) }
let id=try Plan.Identity(data,sprite:7,subtype:0)
precondition(id.scripts.count==1)
let placementID=try Plan.Identity(data,sprite:7,subtype:0,room:room,origin:0,layer:1)
let twinID=try Plan.Identity(data,sprite:7,subtype:0,room:room,origin:1,layer:1)
precondition(placementID.filename != twinID.filename && twinID.filename != id.filename)
let base=Plan(identity:id)
var plan=base
let reward=Draft.choices(data).first!.item
plan.nodes=[.init(id:0,condition:.form,operand:2,action:.say,value:322)]
try plan.append(parent:0,otherwise:false)
try plan.append(parent:0,otherwise:true)
plan.nodes[1].action = .reward
plan.nodes[1].value=reward
plan.customDrop=reward
precondition(plan.tree.map(\.depth)==[0,1,1] && plan.tree[0].label.contains("Zora"))

// Save for the second of two identical actors. The view reads the current
// placement's original index, even after a sibling was removed.
func selectedPlan(_ packet: TabletLibraryData, _ position: Draft.Placement) throws -> Plan {
  let flags=position.flags!
  return Plan(identity:try Plan.Identity(packet,sprite:position.sprite,subtype:flags.subtype,
                                        room:room,origin:position.origin,layer:flags.layer))
}
var carrier=try selectedPlan(data,b)
carrier.customDrop=reward
carrier.nodes=plan.nodes
let folder=root.appendingPathComponent("Yaze/ActorPlans").appendingPathComponent(data.version)
let proposal=folder.appendingPathComponent(carrier.identity.filename)
let previous=try carrier.save(proposal,data:data,before:nil)
var moved=original
try moved.move(1,x:14,y:8)
try moved.remove(0)
let placements=root.appendingPathComponent("resume-placements.json")
_ = try moved.save(placements,baseline:nil)
let fresh=try read("dialogue.json")
let freshRoom=try read("actors.json")
let freshBase=try Draft(room:freshRoom,dialogue:fresh)
let reopenedRows=try freshBase.reopen(Draft.read(placements),dialogue:fresh)
let shifted=reopenedRows.positions![0]
precondition(shifted.origin==1 && shifted.x==14 && shifted.y==8)
let resume=Plan(identity:try Plan.Identity(fresh,sprite:shifted.sprite,subtype:shifted.flags!.subtype,
                                          room:freshRoom,origin:shifted.origin,layer:shifted.flags!.layer))
let recoveredPath=folder.appendingPathComponent(resume.identity.filename)
precondition(recoveredPath==proposal)
let recovered=try resume.reopen(Draft.read(recoveredPath),data:fresh)
precondition(recovered==carrier && recovered.nodes[0].value==322 && recovered.customDrop==reward)
reject { _ = try selectedPlan(fresh,a).reopen(previous,data:fresh) }
reject { _ = try base.reopen(previous,data:fresh) }
for field in ["layer","subtype","entrance","room","version","dialogue","scripts"] {
  var object=try JSONSerialization.jsonObject(with:previous) as! [String:Any]
  var target=object["identity"] as! [String:Any]
  switch field {
  case "version","dialogue": target[field]=String(repeating:"0",count:64)
  case "scripts": target[field]=["replaced"]
  case "layer": target[field]=0
  default: target[field]=1
  }
  object["identity"]=target
  reject { _ = try resume.reopen(JSONSerialization.data(withJSONObject:object),data:fresh) }
}
var continued=recovered
continued.prune(2)
let after=try continued.save(proposal,data:fresh,before:previous)
reject { _ = try recovered.save(proposal,data:fresh,before:previous) }
let finalBytes=try Draft.read(proposal)
let finalPlan=try resume.reopen(finalBytes,data:fresh)
precondition(finalBytes==after && finalPlan==continued)
print("PASS resume original actor 1 now row 0, message $142 and reward, continued save, stale identity and write rejection")

let path=root.appendingPathComponent(id.filename)
let stored=try plan.save(path,data:data,before:nil)
let loaded=try base.reopen(Draft.read(path),data:data)
precondition(loaded==plan && plan.changes(from:base).count==4)
reject { _ = try plan.save(path,data:data,before:nil) }
var stale=try JSONSerialization.jsonObject(with:stored) as! [String:Any]
var identity=stale["identity"] as! [String:Any]
identity["scripts"]=["changed"]
stale["identity"]=identity
reject { _ = try base.reopen(JSONSerialization.data(withJSONObject:stale),data:data) }
let other=Plan(identity:try Plan.Identity(data,sprite:7,subtype:1))
reject { _ = try other.reopen(stored,data:data) }
var bad=plan
bad.nodes[0].yes=0
reject { try bad.validate(data) }
bad=plan; bad.nodes[0].value=99999
reject { try bad.validate(data) }
bad=plan; bad.customDrop=999
reject { try bad.validate(data) }
bad=plan; bad.nodes[0].operand=15
reject { try bad.validate(data) }
bad=plan; bad.nodes[0].no=1
reject { try bad.validate(data) }
plan.prune(1)
try plan.validate(data)
precondition(plan.nodes.count==2 && plan.nodes[0].no==1)
print("PASS native drop roundtrip, actor origin, copy, protected delete, linked form branch, custom reward, reopen, prune and rejection controls")
SWIFT
} > "$tmp/main.swift"
xcrun swift -DMECHANICS_MODEL "$tmp/main.swift" "$tmp"
