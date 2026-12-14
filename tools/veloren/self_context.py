"""Known-self-only guard. No target labels, IDs, or judge state are inputs."""
def filter_scene(scene,own,*,centre_guard=False):
    if own is None:return scene,0
    own_area=(own[2]-own[0])*(own[3]-own[1])
    keep=[]
    for obj in scene["objects"]:
        b=obj["bbox"];area=(b[2]-b[0])*(b[3]-b[1])
        overlap=max(0,min(b[2],own[2])-max(b[0],own[0]))*max(0,min(b[3],own[3])-max(b[1],own[1]))
        fraction=overlap/area
        centre_inside=own[0]<=(b[0]+b[2])*.5<=own[2] and own[1]<=(b[1]+b[3])*.5<=own[3]
        reject=(obj["class"]=="rat" and ((centre_guard and centre_inside) or (fraction>=.85 and area/own_area>=.2))) or (obj["class"]=="apple_drop" and fraction>=.5)
        if not reject:keep.append(obj)
    return {"objects":keep},len(scene["objects"])-len(keep)
