"""The crank as operations for `omablend edit --new`: every place a formula of the frame, no keys."""
import json

A = "((frame - 1) * 7.5)"
PX, PY = "(0 - 0.4 * cos(%s))" % A, "(1 + 0.4 * sin(%s))" % A
X = "(%s + sqrt(2.25 - (%s - 1) * (%s - 1)))" % (PX, PY, PY)
print(json.dumps([
    {"op": "scene", "first": 1, "last": 97, "fps": 24},
    {"op": "add", "kind": "cylinder", "name": "Pin", "position": [-0.4, 1, 0], "rotation": [90, 0, 0], "scale": [0.12, 0.3, 0.12]},
    {"op": "add", "kind": "cube", "name": "Rod", "position": [0.35, 1, 0], "scale": [1.5, 0.1, 0.06]},
    {"op": "add", "kind": "cube", "name": "Piston", "position": [1.1, 1, 0], "scale": [0.5, 0.4, 0.4]},
    {"op": "add", "kind": "cube", "name": "Block", "position": [1.9, 1, 0], "scale": [0.4, 0.4, 0.4]},
    {"op": "drive", "object": "Pin", "drives": {"position.x": PX, "position.y": PY}},
    {"op": "drive", "object": "Rod", "drives": {"position.x": "(%s + %s) / 2" % (PX, X), "position.y": "(%s + 1) / 2" % PY,
                                                "rotation.z": "0 - asin((%s - 1) / 1.5)" % PY}},
    {"op": "drive", "object": "Piston", "drives": {"position.x": X}},
    {"op": "drive", "object": "Block", "drives": {"position.x": "max(1.7, if(frame >= 25, 1.9, %s) + 0.25) + 0.2" % X}}]))
