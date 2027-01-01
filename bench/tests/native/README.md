The bracket and the crank made by hand for each program in its own way: Booleans, live modifiers, formulas,
constraints and drivers, none of which `tools/model.py` writes. `bracket.py` and `crank.py` print operations for
`omablend edit`; `bracket_blender.py` and `crank_blender.py` run in Blender. `test_arms.py` scores them.

`tablecloth.json` and `tablecloth_blender.py` lay the tablecloth with each program's own cloth. Both score 100. No test
runs them, as Blender's takes most of a minute; `test_cloth.py` judges the finished one and wrong ones.

`weathered_post.json` and `weathered_post_blender.py` are the post by each program's own formulas: 99.7 and 100.
`test_post.py` has the wrong ones.

`furry_ball.json` and `furry_ball_blender.py` both score 100; `test_fur.py` has the wrong ones.
