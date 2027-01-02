"""Fixed, public workloads for the optional reasoning effort comparison."""

from typing import NamedTuple


class Turn(NamedTuple):
    prompt: str
    answer: str
    # Order matters: the next path is only revealed by the preceding read.
    reads: tuple[tuple[str, str], ...] = ()


class Task(NamedTuple):
    name: str
    turns: tuple[Turn, ...]
    history: tuple[tuple[str, str], ...] = ()


# Small enough to check independently by enumeration. Do not use the model's
# preferred level or its explanation as a proxy for answer quality.
TEXT = (
    (
        "orders",
        "Seven tasks A through G run one at a time. A precedes D and E; B precedes E "
        "and F; C precedes F; each of D,E,F precedes G. No other restrictions. How many valid "
        "orders are there? Output only the integer.",
        "61",
    ),
    (
        "packing",
        "Optimize the value of exactly three distinct parcels under a total weight "
        "limit of 19. Each pair is (weight,value): (3,5),(4,7),(5,11),(6,13),(8,20),(9,21),"
        "(10,23). Give only the largest feasible total value.",
        "44",
    ),
    (
        "digits",
        "十进制四位偶数中，四个数字互不相同，数字之和为17，千位数字小于百位数字。"
        "共有多少个？只输出整数。",
        "76",
    ),
    (
        "change",
        "Using exactly eleven coins, each worth 1, 2, 5 or 10 cents, make 32 cents. "
        "Coins of the same value are indistinguishable. How many different combinations exist? "
        "Answer with just the number.",
        "6",
    ),
    (
        "matrix",
        "A three-row four-column binary matrix has exactly two ones in each row. "
        "Every column must have at least one one. Rows and columns are labeled. "
        "How many such matrices exist? Return only an integer.",
        "114",
    ),
    (
        "walk",
        "Only the printed integer, no explanation:\n```python\n"
        "def walk(n,x=0):\n    if n==0: return int(x==0)\n"
        "    return sum(walk(n-1,x+d) for d in (-1,0,1) if 0<=x+d<=3)\n"
        "print(walk(8))\n```",
        "322",
    ),
)

# All paths are synthetic and relative to the temporary project. A follow-up
# reuses the actual conversation, never a seeded answer or the source project.
TASKS = tuple(Task(k, (Turn(q, a),)) for k, q, a in TEXT) + (
    Task(
        "invoice",
        (
            Turn(
                "Read invoice.txt with read_project_file. Follow its file reference using the "
                "same tool. Give only the net amount in cents.",
                "1479",
                (
                    (
                        "invoice.txt",
                        "13 items at 125 cents each. Discount policy: ochre.txt",
                    ),
                    (
                        "ochre.txt",
                        "Subtract 12 cents per item and add a flat 10 cents shipping.",
                    ),
                ),
            ),
            Turn(
                "Use read_project_file on correction.txt once. Apply it to the previous net "
                "amount without rereading the other files. Give only the corrected cents.",
                "1423",
                (("correction.txt", "Remove 4 handling charges of 14 cents each."),),
            ),
        ),
    ),
    Task(
        "transit",
        (
            Turn(
                "请先用 read_project_file 读取班次.txt，按文件指引逐份读取，计算最早抵达时刻。"
                "仅输出24小时制 HH:MM。",
                "11:02",
                (
                    (
                        "班次.txt",
                        "周一09:12出发，第一段耗时41分钟。换乘规则在leaf.txt。",
                    ),
                    ("leaf.txt", "换乘至少需要12分钟，下一段班次表在violet.txt。"),
                    (
                        "violet.txt",
                        "发车时间及行程：10:00需30分钟，10:15需55分钟，10:32需30分钟。",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "roster",
        (
            Turn(
                "Use read_project_file to open shifts.txt. Follow its reference with the same "
                "tool. Return only the total number of minutes covered by at least two people.",
                "85",
                (
                    (
                        "shifts.txt",
                        "All shifts on the same day. A 08:15-09:45. More in sage.txt.",
                    ),
                    (
                        "sage.txt",
                        "B 08:40-10:20. C 09:30-10:05. Intervals exclude the end.",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "inventory",
        (
            Turn(
                "Analyze the stock ledger using read_project_file starting at ledger.txt. "
                "Follow the reference. Output only closing stock.",
                "79",
                (
                    (
                        "ledger.txt",
                        "Opening stock 88. Apply events in cedar.txt once per event ID.",
                    ),
                    ("cedar.txt", "Events: e7 +14, e8 -18, e7 +14, e9 -5."),
                ),
            ),
            Turn(
                "Read fix.txt with read_project_file. Apply its correction to your previous "
                "result. Do not reread older files. Output only the new stock.",
                "87",
                (
                    (
                        "fix.txt",
                        "The previous e8 amount should have been -10 instead of -18.",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "weights",
        (
            Turn(
                "The sample data begins in bins.txt. With read_project_file follow the link "
                "and find the weighted mean over all observations. Output only the integer.",
                "17",
                (
                    (
                        "bins.txt",
                        "First group: 8 observations of mean 14. Next group in dune.txt.",
                    ),
                    ("dune.txt", "Second group: 6 observations of mean 21."),
                ),
            ),
        ),
    ),
    Task(
        "outage",
        (
            Turn(
                "Read outages.txt with read_project_file. Follow all references one at a time. "
                "How many minutes in the stated window had any outage? Give only the integer.",
                "92",
                (
                    (
                        "outages.txt",
                        "Window [0,120). Service A unavailable [-7,28). Next: alder.txt",
                    ),
                    ("alder.txt", "Service B unavailable [21,63). Next: mint.txt"),
                    ("mint.txt", "Service C unavailable [91,132)."),
                ),
            ),
        ),
    ),
)

# Held out of the original six-way comparison. The hybrid-only comparison
# includes them in both builds, with no substitutions for failed trials.
PAIRED_TASKS = TASKS + (
    Task(
        "balances",
        (
            Turn(
                "With read_project_file start at invoices.tsv. Follow its reference, "
                "using the same tool. Sum the balances of the non-void invoices "
                "after payments. Count each payment ID once. Output only the integer.",
                "89",
                (
                    (
                        "invoices.tsv",
                        "id\tamount\tvoid\nteal\t84\tno\namber\t117\tyes\nplum\t63\tno\n"
                        "Payments: river.tsv",
                    ),
                    (
                        "river.tsv",
                        "payment\tinvoice\tamount\np1\tteal\t34\np2\tamber\t12\n"
                        "p3\tplum\t24\np1\tteal\t34",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "sensors",
        (
            Turn(
                "先用 read_project_file 读记录.txt，再用同一工具按顺序读取引用文件。"
                "按校正规则，连续达标的最长时段有多少分钟？只输出整数。",
                "15",
                (
                    (
                        "记录.txt",
                        "读数依时间排序：12,14,16,17,18,8,20。校正规则见松木.txt。",
                    ),
                    ("松木.txt", "每个读数减去 2 后再判断。判定和采样说明见竹叶.txt。"),
                    (
                        "竹叶.txt",
                        "校正值不低于 14 即达标。每个读数覆盖独立且连续的 5 分钟。",
                    ),
                ),
            ),
        ),
    ),
)

# Additional text holdouts only for the historical budget experiment.
# These are not part of the multi-arm fit or the original paired suite.
HISTORY_HOLDOUT = (
    (
        "crossing",
        "A robot takes six steps east and five north from the origin, in any order. "
        "It cannot visit (2,2) or (4,3). How many routes are possible? Return only the integer.",
        "150",  # 462 - 6*35 - 35*6 + 6*3*6
    ),
    (
        "rolls",
        "依次掷四次六面骰，点数总和为15，出现了三种不同点数。可能的有序结果有多少种？只输出整数。",
        "84",  # Seven multisets with one repeated value, 12 orderings each.
    ),
    (
        "committee",
        "From six married couples form a committee of four people, with no spouses together. "
        "How many different committees are possible? Output only an integer.",
        "240",  # Choose four couples, then one person from each.
    ),
    (
        "connection",
        "13:20 抵达，需留出 17 分钟换乘。接驳车发车时间及行车分钟数为 13:30/73、13:44/56、"
        "13:59/39、14:10/33。下车后还要走 9 分钟。最早几点到达？只输出 24 小时制 HH:MM。",
        "14:47",
    ),
)
HISTORY_TASKS = PAIRED_TASKS + tuple(Task(k, (Turn(q, a),)) for k, q, a in HISTORY_HOLDOUT)

# Independent of calibration. Check by enumerating subsets, permutations,
# assignments and paths respectively, not by asking another model.
HIGH_HOLDOUT = (
    (
        "crew",
        "从编号 0 至 7 的八人中选出四人，不计顺序。编号小于 4 的至少两人，"
        "偶数编号恰好两人，且 1 和 4 不能同时入选。共有几种选法？只输出整数。",
        "20",
    ),
    (
        "queue",
        "Arrange S,T,U,V,W,X in a line. S must precede T, T must precede W, "
        "and U must precede V. T and V cannot be adjacent. How many arrangements "
        "are possible? Return only the integer.",
        "40",
    ),
    (
        "batches",
        "优化三条相同生产线的完工时间。八批任务各耗时 11、9、8、7、6、5、4、3 分钟。"
        "各线可并行，线内串行，每批不可拆分。11 和 4 分钟的两批须在同一条线，9 和 5 分钟"
        "的两批不能在同一条线。全部完成最少需要多少分钟？只输出整数。",
        "18",
    ),
    (
        "states",
        "What does this Python program print? Output just the integer.\n"
        "```python\na = [1]\nfor _ in range(8):\n"
        "    a = [v % 11 for x in a for v in (x + 3, 2*x + 1)]\nprint(a.count(2))\n```",
        "23",
    ),
)
HIGH_TASKS = HISTORY_TASKS + tuple(Task(k, (Turn(q, a),)) for k, q, a in HIGH_HOLDOUT)

# Freeze four more holdouts before the native / calculation trials. Enumerate
# labeled allocations, circular subsets, compatible triples and intervals.
TRIAL_HOLDOUT = (
    (
        "bins",
        "把16个相同的球分到甲乙丙丁四个盒子，每盒至少1个、至多6个。甲比丁少，"
        "乙的球数为偶数。共有几种分法？只输出整数。",
        "29",
    ),
    (
        "ring",
        "Pick exactly four of eleven seats numbered 0 through 10 around a circle. "
        "Leave at least one unchosen seat between consecutive picks (10 neighbors 0). Their numbers must "
        "sum to a multiple of three. Count distinct subsets, not rotations of an "
        "unlabeled circle. Output only the integer.",
        "19",
    ),
    (
        "shifts",
        "Optimize total pay for exactly three non-overlapping shifts. Times are "
        "half-open. (Start,end,pay): (0,4,13),(1,3,9),(3,7,10),(4,6,8),(5,9,14),"
        "(6,8,7),(7,10,12),(8,11,13),(10,12,10). Return only the maximum pay.",
        "37",
    ),
    (
        "intervals",
        "下面代码输出什么？只输出整数。\n```python\n"
        "p = [0]\nfor n in [3,-1,2,0,-3,4,-2,1,5,-4,1,2,-2,3,4,-1]:\n"
        "    p.append(p[-1]+n)\nprint(sum(p[j]-p[i]>=4 for j in range(1,len(p)) "
        "for i in range(j-1,-1,-2)))\n```",
        "34",
    ),
)
TRIAL_TASKS = HIGH_TASKS + tuple(Task(k, (Turn(q, a),)) for k, q, a in TRIAL_HOLDOUT)

# Frozen after calibration. Include cheap counting and non-counting controls,
# not just tasks where an extra model round might pay for itself.
SELECTIVE_HOLDOUT = (
    (
        "runs",
        "How many binary strings of length 11 have exactly five ones, exactly two "
        "adjacent pairs of ones (count overlaps), and no three consecutive ones? "
        "Output only the integer.",
        "105",  # Three orders of runs 2,2,1; choose three of seven gaps.
    ),
    (
        "quartets",
        "正整数 0<a<b<c<d<20 满足 a+b+c+d=39，且 a*d+b*c 是 5 的倍数。"
        "共有多少组解？只输出整数。",
        "25",  # Enumerate increasing quadruples, or solve for d and filter.
    ),
    (
        "letters",
        "Choose exactly three distinct letters from ABCDEFGHI. At most one may "
        "be a vowel (A,E,I). How many unordered selections? Reply only with the number.",
        "65",  # C(6,3) + 3*C(6,2).
    ),
    (
        "tour",
        "优化一个环游方案：从 0 出发，恰好经过其余各点一次后回到 0。"
        "各点间距离矩阵为 [[0,4,11,8,2],[4,0,6,7,9],[11,6,0,3,10],"
        "[8,7,3,0,5],[2,9,10,5,0]]。最长单段距离最小是多少？只输出整数。",
        "6",  # 0-1-2-3-4-0. Vertex 2 has only one edge below six.
    ),
)
SELECTIVE_TASKS = TRIAL_TASKS + tuple(
    Task(k, (Turn(q, a),)) for k, q, a in SELECTIVE_HOLDOUT
)

# Separate evaluation suite for the blind two-method study. Never append
# these to SELECTIVE_TASKS: that older suite alone supplies calibration.
CROSS_TEXT = (
    (
        "shell",
        "How many integer points (x,y) satisfy 12 <= x*x + y*y <= 52 and "
        "x+y leaves remainder 1 modulo 3? Return only the count.",
        "44",
    ),
    (
        "frames",
        "在格纸上选矩形 [a,b]×[c,d]，端点为整数，0≤a<b≤7，0≤c<d≤5。"
        "点 (3,2) 必须严格在内部，面积 (b-a)*(d-c) 为 4 的倍数且不是正方形。"
        "共有多少个不同的矩形？只输出整数。",
        "32",
    ),
    (
        "tune",
        "A tune has exactly five pitches, each from 1 to 5. Neighboring pitches "
        "differ and at least one adjacent absolute difference is 3. How many "
        "ordered tunes have pitch sum 14? Answer with the integer only.",
        "114",
    ),
    (
        "lamps",
        "三盏灯 ABC 初始全灭。七个开关分别翻转 A、AB、B、AC、BC、ABC、C，"
        "费用依次为 4、6、1、3、2、7、5。选至少两个、至多五个开关各按一次，"
        "费用总和不超过 14，最后只有 A 和 C 亮。共有多少种开关集合？只输出整数。",
        "8",
    ),
    (
        "mosaic",
        "How many ordered strips of tiles have lengths that sum to exactly 12? "
        "Use only lengths 1, 2 and 3, at least one of each. Two length-3 tiles cannot "
        "touch. Equal lengths are indistinguishable. Just the integer.",
        "547",
    ),
    (
        "sails",
        "三角形帆的整数边长 2≤a≤b≤c≤18，且 24≤a+b+c≤33。"
        "共有多少种非退化钝角三角形帆？全等只算一次，只输出整数。",
        "100",
    ),
    (
        "scales",
        "Weights 1 through 6 can each go left, right or stay unused. Exactly two "
        "are unused. How many placements have absolute difference between pan "
        "totals exactly 3? Left and right are labeled. Integer only.",
        "18",
    ),
    (
        "markets",
        "有多少对有序整数 (x,y) 满足 1≤x≤15、1≤y≤12、x≠y 且 "
        "x*y+x+2*y 为 5 的倍数？只输出整数。",
        "25",
    ),
    (
        "pendant",
        "How many circular necklaces have exactly three red beads and exactly "
        "six green beads with no adjacent reds? Rotations are identical; mirrors "
        "are distinct unless a rotation matches. Return only the integer.",
        "4",
    ),
    (
        "arches",
        "How many balanced parenthesis strings of exactly six pairs reach "
        "nesting depth exactly three but never exceed it? Just the integer.",
        "57",
    ),
    (
        "galleries",
        "五件不同的展品放入三个有编号的展厅，每厅至少一件且至多两件。"
        "不考虑厅内顺序，共有多少种分配方法？只输出整数。",
        "90",
    ),
    (
        "switchyard",
        "Directed edges by outgoing destinations: P:ABC, A:BD, B:CD, C:DE, "
        "D:EF, E:FT, F:T, T:none. How many paths from P to T use at least "
        "four and at most five edges? Output the integer only.",
        "17",
    ),
    (
        "chain",
        "Optimize parenthesization of a matrix chain with dimensions "
        "8×3, 3×9, 9×4, 4×7, 7×2 in that order. Use ordinary dense matrix "
        "multiplication. Return only the minimum number of scalar multiplications.",
        "230",
    ),
    (
        "radios",
        "优化四个电台的频段分配，每台一个频段，四个频段各用一次。各台在频段 "
        "1 到 4 的收益为 [[8,6,1,9],[5,8,7,2],[6,3,9,5],[7,4,2,8]]。"
        "第一台和第四台的频段编号之差的绝对值至少为二。只输出最大总收益。",
        "33",
    ),
    (
        "splices",
        "Optimize the cost of joining cables of length 2,3,4,7,9,13 into "
        "one. Each splice replaces any two pieces with one of their combined "
        "length and costs that length. Return only the minimum total cost.",
        "90",
    ),
    (
        "mutate",
        "只输出下面代码打印的整数。\n```python\na=[4,1,8,2,6]\n"
        "for i in [1,3,0,2,4,1,0]:\n    a[i]=(a[i-1]+2*a[(i+1)%5])%13\n"
        "print(sum((i+1)*v for i,v in enumerate(a)))\n```",
        "114",
    ),
    (
        "rotate",
        "What integer is printed? Integer only.\n```python\n"
        "a=list(range(1,10))\nb=[]\nwhile a:\n    for _ in range(2):\n"
        "        a.append(a.pop(0))\n    b.append(a.pop(0))\nprint(sum(b[::2]))\n```",
        "23",
    ),
    (
        "museum",
        "A 31-day month starts on Thursday. A museum closes on Tuesdays, Sundays "
        "and the 23rd. On how many days does it open? Just the integer.",
        "22",
    ),
    (
        "tempo",
        "乐曲先演奏 48 小节三四拍，每分钟 96 个四分音符，休止 7 秒，再演奏 "
        "24 小节五四拍，每分钟 120 个四分音符。全程多少秒？只输出整数。",
        "157",
    ),
    (
        "dictionary",
        "List all distinct permutations of BANANA in ascending alphabetical "
        "order, numbered from 1. Return only the rank of BANANA as an integer.",
        "35",
    ),
    (
        "zoom",
        "An image of 1920 by 1080 is cropped to the largest centered square "
        "and scaled to 40 percent of its side. How many pixels are in the "
        "result? Return only the integer.",
        "186624",
    ),
    (
        "booklet",
        "骑马订小册子有 68 页，按标准顺序拼版，每张纸正反面合计四页。"
        "第 19 页所在的那张纸上最大的页码是多少？只输出整数。",
        "50",
    ),
)

CROSS_TASKS = tuple(Task(k, (Turn(q, a),)) for k, q, a in CROSS_TEXT) + (
    Task(
        "stencil",
        (
            Turn(
                "Read stencil.txt with read_project_file. Follow its reference with the "
                "same tool and output only the final five digits without spaces.",
                "23014",
                (
                    (
                        "stencil.txt",
                        "Start with 30421. Apply the rule in perm.txt twice.",
                    ),
                    (
                        "perm.txt",
                        "In each pass copy old positions 3,5,4,2,1 in order, numbered from 1.",
                    ),
                ),
            ),
            Turn(
                "Read fold.txt once with read_project_file. Transform the previous result "
                "without rereading earlier files. Output only the five digits.",
                "14230",
                (
                    (
                        "fold.txt",
                        "Move the final two digits to the front in their original order.",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "screening",
        (
            Turn(
                "用 read_project_file 从影展.txt 开始，依次读取引用的文件。"
                "只输出放映结束的 24 小时时刻 HH:MM。",
                "21:14",
                (
                    (
                        "影展.txt",
                        "18:37 开始，先看 52 分钟短片。片间活动见 foyer.txt。",
                    ),
                    (
                        "foyer.txt",
                        "活动持续 17 分钟，随后立即放正片，时长见 feature.txt。",
                    ),
                    ("feature.txt", "正片 88 分钟，已含片尾字幕。"),
                ),
            ),
            Turn(
                "用 read_project_file 仅读取延长.txt，据此调整上次的结束时间，"
                "不要重读旧文件。只输出新的 HH:MM。",
                "21:23",
                (("延长.txt", "活动延长 12 分钟，正片剪短 3 分钟。"),),
            ),
        ),
    ),
    Task(
        "fractal",
        (
            Turn(
                "Use read_project_file to read seed.txt and the file it names. Return "
                "only the number of B symbols after the specified number of passes.",
                "76",
                (
                    (
                        "seed.txt",
                        "Begin with AB. Apply rules from rewrite.txt five times.",
                    ),
                    (
                        "rewrite.txt",
                        "In each simultaneous pass replace A by ABA and B by AA.",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "palette",
        (
            Turn(
                "Read votes.txt with read_project_file and follow its link. Output "
                "only the winning color's uppercase letter.",
                "G",
                (
                    (
                        "votes.txt",
                        "Rankings by bloc: 4 RGB, 3 GBR, 2 BGR. Scoring in points.txt.",
                    ),
                    (
                        "points.txt",
                        "Each voter gives 3 points to first, 2 to second, 0 to last.",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "circuit",
        (
            Turn(
                "先用 read_project_file 读线路.txt，再逐一读取它指向的文件。"
                "只输出到达的终点字母。",
                "C",
                (
                    ("线路.txt", "从 A 出发，路线在 trail.txt。"),
                    (
                        "trail.txt",
                        "依次向右、左、右、右。查 routes.txt 确定每一步的去向。",
                    ),
                    ("routes.txt", "各站的左右出口依次为 A:BC, B:DA, C:BD, D:AC。"),
                ),
            ),
        ),
    ),
    Task(
        "press",
        (
            Turn(
                "With read_project_file read press.txt and its reference. Return "
                "only the number of full sheets required, as an integer.",
                "38",
                (
                    (
                        "press.txt",
                        "Print 410 labels, 12 per sheet. Waste rule in feed.txt.",
                    ),
                    (
                        "feed.txt",
                        "Two sheets are discarded on setup, then every 20th sheet fed "
                        "after setup is unusable. No other losses.",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "chimes",
        (
            Turn(
                "Read bells.txt using read_project_file. Follow its link and give "
                "only the number of simultaneous chimes in the stated window.",
                "3",
                (
                    (
                        "bells.txt",
                        "First bell every 12 minutes from minute 2. Read echo.txt.",
                    ),
                    (
                        "echo.txt",
                        "Second every 18 minutes from minute 8. Include minutes 0 through 100.",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "screen",
        (
            Turn(
                "用 read_project_file 依次读取幕布.txt 及它引用的文件。"
                "求可见区域面积，只输出平方厘米数。",
                "8316",
                (
                    (
                        "幕布.txt",
                        "幕布宽 120 厘米，高 90 厘米，遮挡规则见 border.txt。",
                    ),
                    ("border.txt", "左右各遮 6 厘米，上遮 8 厘米、下遮 5 厘米。"),
                ),
            ),
        ),
    ),
)

# Holdout for the single-generation trial, separate from both earlier studies.
LOCAL_TEXT = (
    (
        "canoes",
        "Eight paddlers weigh 38,42,46,49,52,55,58,60 kg. Pair everyone into "
        "four identical canoes. Each pair has a sum of at most 104 kg and a "
        "weight difference of at most 19 kg. How many pairings are there? "
        "Ignore seat order. Return only the count.",
        "2",
    ),
    (
        "planter",
        "4 行 5 列的花架，行列从 1 开始编号。每行恰好放一盆，每列至多一盆。"
        "相邻行的两盆不能在相邻列。行号与列号之和为偶数的盆恰好两盆。"
        "花盆相同，共有多少种摆法？只输出整数。",
        "12",
    ),
    (
        "shelves",
        "How many ordered lists (a,b,c,d) of four distinct integers from 1 to 8 "
        "satisfy a+2*b+3*c+d=32, a<c and b>d? Integer only.",
        "20",
    ),
    (
        "banners",
        "一串六面小旗从左到右排列，每面可选红、蓝、绿、黄四种颜色之一，分别值 2、3、5、7 分。"
        "每种颜色至少出现一次，相邻两面不同色，总分之和恰好为 24。共有多少种颜色序列？只输出整数。",
        "84",
    ),
    (
        "turbines",
        "Two pumps fill a tank in a and b minutes respectively. Together they fill "
        "it in c minutes at the same constant rates: 1/a+1/b=1/c. How many "
        "integer triples satisfy 1<=a<b<=20 and 1<=c<=9? Just the count.",
        "6",
    ),
    (
        "canvas",
        "从 0≤x≤4、0≤y≤3 的整点中选三个不同的点画三角形。按坐标位置区分，"
        "同一组三点只算一次。满足面积×2=6 的三角形有多少个？只输出整数。",
        "110",
    ),
    (
        "tank",
        "A reservoir starts with 2 units. Each of seven moves adds 2 or takes away 1. "
        "After each move it must contain at least 0 and at most 6 units. "
        "How many move sequences give a net change (sum of moves) of +2? "
        "Output the integer only.",
        "27",
    ),
    (
        "stages",
        "两场表演的时段分别为 [a,a+4) 和 [b,b+5)，开始时刻是非负整数，"
        "a+4≤14 且 b+5≤14。两场重叠的时长恰好为 2。共有多少对 (a,b)？只输出整数。",
        "16",
    ),
    (
        "wards",
        "Six labeled rooms A to F form a cycle with an extra door A-D. Paint "
        "each room red, white or blue. Rooms joined by a door must differ. "
        "Use each color at least once and red exactly twice. How many colorings? "
        "Return only the count.",
        "24",
    ),
    (
        "folios",
        "五份文件各有自己的文件夹。每个夹子放恰好一份文件，每份文件使用恰好一次。"
        "任何文件都不能放到自己的夹子里，也不能有两份文件互换夹子。共有多少种放法？只输出整数。",
        "24",
    ),
    (
        "pavers",
        "Cover a board two rows tall and ten columns wide with identical dominoes. "
        "Each covers exactly two edge-adjacent cells. Use exactly four vertical "
        "dominoes. How many tilings, counting reflected layouts separately when "
        "different? Integer only.",
        "35",
    ),
    (
        "alphabet",
        "How many distinct subsequences of CABACAB have length four, contain "
        "exactly one C and contain at least one A and at least one B? "
        "Count equal strings only once. Return just the integer.",
        "13",
    ),
    (
        "plank",
        "Optimize the cutting order on a plank of length 25. Make cuts at original "
        "coordinates 3,7,10,14,19. Each cut costs the length of the piece being "
        "cut. Output only the minimum total cost.",
        "64",
    ),
    (
        "depots",
        "优化两个快递站的选址。从一条直线上坐标为 0、2、4、8、11、15 的六个村中选两个。"
        "各村包裹数依次为 2、5、1、4、3、6，每个包裹都送到距离最近的站。"
        "只输出所有包裹运送距离之和的最小值。",
        "42",
    ),
    (
        "harvest",
        "Optimize a harvest: pick exactly six of ten rows, never three consecutive "
        "rows. Yields in order are 6,11,9,4,10,12,2,8,7,5. Return only the "
        "maximum total yield.",
        "57",
    ),
    (
        "mirror",
        "只输出以下 Python 程序打印的整数。\n```python\nb=[1,4,2]\n"
        "for i in range(6):\n    b=(b+[sum(b[-3:])%11])[::-1]\n"
        "print(sum(i*x for i,x in enumerate(b,1)))\n```",
        "133",
    ),
    (
        "sprout",
        "What integer does this print? Answer only with that integer.\n```python\n"
        "def f(n):\n    if n<2: return n+1\n    return f(n-1)+2*f(n-2)+n%3\n"
        "print(f(9))\n```",
        "730",
    ),
    (
        "mix",
        "A barrel contains 80 L of juice. Twice in succession, remove one "
        "quarter of the well-mixed liquid and replace it with water. "
        "How many liters of juice remain? Integer only.",
        "45",
    ),
    (
        "ferryclock",
        "渡轮于出发地时间 22:48 开船，航行 6 小时 37 分。目的地的时钟比出发地快 "
        "3 小时，途中不调夏令时。只输出到达当地时间 HH:MM。",
        "08:25",
    ),
    (
        "middle",
        "Sort the letters of WATERMELON alphabetically, keeping duplicates. "
        "Output just the two central letters in that order, no spaces.",
        "MN",
    ),
    (
        "patch",
        "在 35 列、23 行的长方形格子里，将最外面两圈全部涂色，角落不重复计算。"
        "只输出涂色格子的总数。",
        "216",
    ),
    (
        "towers",
        "Three beacons flash every 6, 10 and 15 seconds, starting together at "
        "second zero. How many simultaneous flashes occur in the next 180 "
        "seconds, excluding zero but including second 180? Integer only.",
        "6",
    ),
)

LOCAL_TASKS = tuple(Task(k, (Turn(q, a),)) for k, q, a in LOCAL_TEXT) + (
    Task(
        "spindle",
        (
            Turn(
                "Using read_project_file, start at dial.txt and follow its reference. "
                "Return just the final uppercase word.",
                "NETPLA",
                (
                    ("dial.txt", "Start with PLANET. Apply spindle.txt three times."),
                    ("spindle.txt", "Move the final letter to the front once."),
                ),
            ),
            Turn(
                "Read odd.txt once with read_project_file. Apply it to your previous "
                "result without rereading old files. Output only the letters.",
                "NTL",
                (
                    (
                        "odd.txt",
                        "Keep positions 1, 3 and 5 in order, counting from the left.",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "tickets",
        (
            Turn(
                "用 read_project_file 从票务.txt 开始依次读完引用的文件。求结余金额，只输出整数。",
                "3960",
                (
                    ("票务.txt", "售出 124 张票，单价 35 元，支出见场租.txt。"),
                    ("场租.txt", "每小时 95 元，需要支付的小时数见时长.txt。"),
                    ("时长.txt", "按 4 小时计费，没有其他收支。"),
                ),
            ),
            Turn(
                "用 read_project_file 仅读取更正.txt，按上次的结余更新，不重读旧文件。只输出新结余的整数金额。",
                "3985",
                (("更正.txt", "场租少收一小时，另有两张票按原价全额退款。"),),
            ),
        ),
    ),
    Task(
        "waveform",
        (
            Turn(
                "Use read_project_file starting at signal.txt. Follow its reference. "
                "Return the final digits only, without separators.",
                "911",
                (
                    (
                        "signal.txt",
                        "Begin with 314159. Apply adjacent.txt for three passes.",
                    ),
                    (
                        "adjacent.txt",
                        "Replace the whole string by the last digit of each adjacent "
                        "pair's sum in order, shortening the string by one per pass.",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "orchard",
        (
            Turn(
                "用 read_project_file 读果园.txt，再读它引用的文件。只输出保留的树木数量。",
                "72",
                (
                    (
                        "果园.txt",
                        "15 行 9 列，每个位置一棵树，编号均从 1 开始。规则见修整.txt。",
                    ),
                    ("修整.txt", "移除行号是 4 的倍数或列号是 3 的倍数的所有树。"),
                ),
            ),
        ),
    ),
    Task(
        "paints",
        (
            Turn(
                "With read_project_file read cans.txt and the files it points to in sequence. "
                "Output only the total volume in liters.",
                "81",
                (
                    (
                        "cans.txt",
                        "Order 3 ochre, 5 teal, 2 ivory cans. Sizes in sizes.txt.",
                    ),
                    (
                        "sizes.txt",
                        "Ochre: 9 L; teal: 8 L. Ivory is specified in white.txt.",
                    ),
                    ("white.txt", "Ivory: 7 L per can."),
                ),
            ),
        ),
    ),
    Task(
        "filter",
        (
            Turn(
                "Read batch.txt with read_project_file and follow the link. "
                "Output only the sum of the retained entries.",
                "31",
                (
                    (
                        "batch.txt",
                        "9, 13, 3, 12, 8, 6, 10. Selection rules: sieve.txt.",
                    ),
                    (
                        "sieve.txt",
                        "Discard numbers below eight and all multiples of three.",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "pedals",
        (
            Turn(
                "用 read_project_file 依次读取骑行.txt 和它引用的文件。只输出总距离的整数公里数。",
                "97",
                (
                    ("骑行.txt", "甲、乙、丙路线分别骑了 8、5、3 圈。里程见单圈.txt。"),
                    ("单圈.txt", "甲每圈 4 公里，乙每圈 7 公里，丙每圈 10 公里。"),
                ),
            ),
        ),
    ),
    Task(
        "airmail",
        (
            Turn(
                "Start at mail.txt using read_project_file. Follow its reference and "
                "output only the delivery time as HH:MM on a 24-hour clock.",
                "11:58",
                (
                    (
                        "mail.txt",
                        "Picked up at 09:16. Sorting takes 48 minutes. Next: route.txt.",
                    ),
                    (
                        "route.txt",
                        "Wait 23 minutes after sorting, then travel 91 minutes. Deliver immediately.",
                    ),
                ),
            ),
        ),
    ),
)

# Fresh evaluation only. Include both full integer domains and unsupported
# lookalikes, as well as optimization, ordinary chat and real file reads.
CERTIFIED_TEXT = (
    (
        "cone",
        "Count integer solutions: -7<=x<=7, -5<=y<=6, 1<=z<=8, "
        "x*x+y*y<=5*z, x-y<z, x+y!=z. Integer only.",
        "479",
    ),
    (
        "coupons",
        "整数解有多少组：0≤a≤7，1≤b≤6，0≤c≤5，0≤d≤4，"
        "a+b+c+d=11，2×a+5×b+3×c+4×d≤39，b+d>a。只输出整数。",
        "33",
    ),
    (
        "tilt",
        "Count integer solutions: -8<=p<=9, -6<=q<=7, -3<=t<=6, "
        "p*q>=t+9, p+t<2*q, p!=q. Integer only.",
        "280",
    ),
    (
        "tileslope",
        "整数解有多少组：1≤x≤12，1≤y≤14，1≤z≤9，"
        "x×y+z×z≤52，x+2×y≥3×z，x<y。只输出整数。",
        "204",
    ),
    (
        "radii",
        "Count integer solutions: 1<=m<=15, 1<=n<=18, 1<=p<=7, "
        "m*m+n*n=p*p+16, m!=n. Integer only.",
        "14",
    ),
    (
        "balancebeam",
        "整数解有多少组：0≤w≤5，0≤x≤6，0≤y≤6，0≤z≤7，"
        "w+x=y+z，w×z<x×y，w+y≥5。只输出整数。",
        "62",
    ),
    (
        "curves",
        "Count integer solutions: -5<=a<=4, -4<=b<=5, -4<=c<=6, "
        "a*b+c>=4, a-b*c<=3, a+c>b. Integer only.",
        "175",
    ),
    (
        "wedge",
        "整数解有多少组：−4≤u≤30，0≤v≤35，3×u+2×v<79，2×u−v≥−9，u+v≠21。只输出整数。",
        "407",
    ),
    (
        "rungs",
        "Count integer solutions: 0<=i<=7, 0<=j<=6, i<j, j!=5. Integer only.",
        "16",
    ),
    (
        "singlezero",
        "Count integer solutions: 0<=a<=10, 0<=b<=12, 0<=c<=7, "
        "2*a+b+c=19, with exactly one of a,b,c zero. Integer only.",
        "11",
    ),
    (
        "keypad",
        "从按键 1 到 6 中依次按五次，按过的键可以再用。相邻两次数字之差的绝对值为 1 或 2，"
        "五次数字之和为 17。共有多少种按键序列？只输出整数。",
        "45",
    ),
    (
        "bishops",
        "On a 5 by 7 board, how many unordered pairs of different squares "
        "do not lie on a common diagonal of either slope +1 or -1? Only the integer.",
        "495",
    ),
    (
        "drawers",
        "11 个抽屉编号从 1 到 11，从 1 至 4 中选两个，从 7 至 11 中选两个，"
        "不计顺序，四个不同编号之和要大于 24。共有多少种选法？只输出整数。",
        "15",
    ),
    (
        "lathe",
        "Optimize the schedule on one lathe. All jobs are ready at time zero. "
        "Their (duration, weight) pairs are (4,3),(7,6),(2,5),(6,2),(3,4). "
        "Run each job once, one at a time, without interruption. Return only the minimum "
        "sum of weight times completion time.",
        "194",
    ),
    (
        "scrapbook",
        "优化相册排版：九组照片按固定顺序各有 8、3、11、5、6、9、2、7、4 张。"
        "分成四个连续非空区段，不拆分任何一组。最多张数与最少张数的区段之间的差最小是多少？只输出整数。",
        "5",
    ),
    (
        "carousel",
        "What does this Python program print? Only the integer.\n```python\n"
        "q=[2,7,1]\nfor i in range(6):\n    q.append(q.pop(0)+q[-1]-i)\nprint(sum(q))\n```",
        "37",
    ),
    (
        "ladder",
        "只输出这个 Python 程序打印的整数。\n```python\na=[2,5,1,4]\n"
        "for j in range(3):\n    for i in range(1,4):\n        a[i]+=a[i-1]\nprint(a[-1])\n```",
        "57",
    ),
    (
        "candle",
        "Two meters start at 2820 and 1020. Every second the first falls by 3 and "
        "the second rises by 2. After how many seconds are they equal? Only the integer.",
        "360",
    ),
    (
        "rollpaper",
        "17 段纸带各长 8 米，首尾相连不损耗，再剪成每段 6 米。最多得到几段完整的 6 米纸带？只输出整数。",
        "22",
    ),
    (
        "honey",
        "Mix 500 g of 30% syrup with 250 g of 60% syrup by weight. "
        "What percentage is sugar? Only the number, no percent sign.",
        "40",
    ),
    (
        "capitals",
        "只保留 laKeSiDePaTh 里的大写英文字母，按原顺序输出，除此以外不输出任何文字。",
        "KSDPT",
    ),
    (
        "outer",
        "How many integers from 1 through 99 contain the digit 4 at least once? "
        "Just the integer.",
        "19",
    ),
)

CERTIFIED_TASKS = tuple(Task(k, (Turn(q, a),)) for k, q, a in CERTIFIED_TEXT) + (
    Task(
        "bakery",
        (
            Turn(
                "Start at order.txt with read_project_file and follow its reference. "
                "Output only the minimum number of boxes needed.",
                "15",
                (
                    ("order.txt", "Ship 173 muffins. See cartons.txt for packaging."),
                    ("cartons.txt", "Each box holds at most 12 muffins."),
                ),
            ),
            Turn(
                "Read returns.txt with read_project_file, using your previous result "
                "without rereading anything. Output just the new number of empty slots.",
                "12",
                (("returns.txt", "Remove 5 muffins, keep all the same boxes."),),
            ),
        ),
    ),
    Task(
        "trailhead",
        (
            Turn(
                "用 read_project_file 从路标.txt 开始依次读完引用的文件，只输出得到的大写字母串。",
                "SBMLO",
                (
                    ("路标.txt", "单词为 BLOSSOM，取字母的步骤见坐标.txt。"),
                    ("坐标.txt", "从左到右编号 1 到 7，依次取第 4、1、7、2、6 位。"),
                ),
            ),
            Turn(
                "用 read_project_file 仅读变换.txt，不重读旧文件，按要求处理上次的结果。只输出新字母串。",
                "OLMRS",
                (("变换.txt", "把上次得到的字母串倒序，再将其中的 B 改为 R。"),),
            ),
        ),
    ),
    Task(
        "studio",
        (
            Turn(
                "Use read_project_file starting at studio.txt, then follow each reference. "
                "Return only the finish time in 24-hour HH:MM format.",
                "16:05",
                (
                    (
                        "studio.txt",
                        "Recording starts at 14:42. Duration is in song.txt.",
                    ),
                    (
                        "song.txt",
                        "Record for 65 minutes then immediately do the work in edit.txt.",
                    ),
                    ("edit.txt", "Edit for 18 minutes, then finish."),
                ),
            ),
        ),
    ),
    Task(
        "vases",
        (
            Turn(
                "用 read_project_file 读花瓶.txt 及其引用文件。只输出剩余的花枝数量。",
                "101",
                (
                    ("花瓶.txt", "九箱鲜花，每箱 17 枝。用量见插花.txt。"),
                    ("插花.txt", "四个花瓶各用掉 13 枝。"),
                ),
            ),
        ),
    ),
    Task(
        "silk",
        (
            Turn(
                "Read silk.txt with read_project_file and follow its reference. "
                "Return just the maximum number of finished ribbons.",
                "36",
                (
                    ("silk.txt", "One roll measures 345 cm. See ribbon.txt."),
                    (
                        "ribbon.txt",
                        "Each whole 28 cm section yields three ribbons. Discard leftovers.",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "schools",
        (
            Turn(
                "用 read_project_file 从班级.txt 开始读完引用文件，求全部六个班人数的中位数。只输出数值。",
                "24.5",
                (
                    ("班级.txt", "甲、乙、丙班人数分别为 22、31、16。另见分部.txt。"),
                    ("分部.txt", "丁、戊、己班人数分别为 29、25、24。"),
                ),
            ),
        ),
    ),
    Task(
        "gallerypass",
        (
            Turn(
                "Read entry.txt with read_project_file and follow its links in sequence. "
                "Give only the final price in whole dollars.",
                "145",
                (
                    (
                        "entry.txt",
                        "Four adults and three children. Rates in admission.txt.",
                    ),
                    (
                        "admission.txt",
                        "Adults cost 28 dollars each; children 15 dollars each. Apply discount.txt.",
                    ),
                    ("discount.txt", "Subtract 12 dollars once per group."),
                ),
            ),
        ),
    ),
    Task(
        "crates",
        (
            Turn(
                "用 read_project_file 读包装.txt 及其引用的文件。只输出总共包装的物品件数。",
                "112",
                (
                    (
                        "包装.txt",
                        "共有六层，层号从 1 到 6，每层的箱数等于层号。每箱件数见容量.txt。",
                    ),
                    ("容量.txt", "每箱物品的件数为所在层层号加一。"),
                ),
            ),
        ),
    ),
)

# Evaluation only. The earlier certified panel supplies calibration, not
# this new mix of formal inputs, prose, optimization and ordered reads.
FALLBACK_TEXT = (
    (
        "crossarea",
        "Count integer solutions: 1<=a<=7, 0<=b<=6, 0<=c<=5, 1<=d<=6, "
        "a*d-b*c=2, a+d>b+c. Integer only.",
        "49",
    ),
    (
        "eclipse",
        "整数解有多少组：−10≤x≤11，−8≤y≤9，x×x+y×y≤85，"
        "x×x+y×y>24，x−2×y<7，y≠0。只输出整数。",
        "125",
    ),
    (
        "totals",
        "Count integer solutions: 0<=p<=11, 1<=q<=14, -2<=r<=19, "
        "3*p+4*q=2*r+17, q>p, p*r<=82. Integer only.",
        "22",
    ),
    (
        "stairwell",
        "整数解有多少组：1≤x≤10，2≤y≤14，3≤z≤17，x<y，y<z，"
        "x×y≥z+3，x+z≤2×y+1。只输出整数。",
        "288",
    ),
    (
        "bands",
        "Count integer solutions: 1<=a<=6, 0<=b<=7, 1<=c<=6, 0<=d<=7, "
        "a*b+c*d>=22, a+b<c+d, a!=c, b!=d. Integer only.",
        "410",
    ),
    (
        "saddles",
        "整数解有多少组：−6≤u≤8，−7≤v≤7，−6≤w≤12，"
        "u×u−v×v=2×w，u+w≥v，u×v<12。只输出整数。",
        "38",
    ),
    (
        "fanout",
        "Count integer solutions: 0<=h<=12, 0<=k<=11, 0<=t<=17, "
        "h+k+t=21, h*h+k*k<3*t+73, h!=k, h*t>k+k. Integer only.",
        "61",
    ),
    (
        "hills",
        "整数解有多少组：−12≤a≤18，−14≤b≤17，a×b≥−15，"
        "a−b<8，b×b<4×a+35，a+b>2。只输出整数。",
        "102",
    ),
    (
        "tiers",
        "Count integer solutions: 1<=f<=6, 1<=g<=7, 3<=h<=9, f<=g, g<h, f!=2. Integer only.",
        "82",
    ),
    (
        "offgrid",
        "Count integer solutions: 1<=x<=8, 1<=y<=8, 1<=z<=8, "
        "x+y+z=16, x*y>z, with exactly two odd coordinates. Integer only.",
        "28",
    ),
    (
        "knightwalk",
        "在 4 行 5 列的棋盘上，国际象棋的马从 (1,1) 出发，恰好跳五步到 (3,4)。"
        "每步一维移动 1 格另一维移动 2 格，不可出界或重复访问任何格子。共有多少条路径？只输出整数。",
        "11",
    ),
    (
        "tricolor",
        "How many strings of length seven over A, B, C start and end with the "
        "same letter, contain exactly three Bs and have no equal adjacent letters? Integer only.",
        "20",
    ),
    (
        "pavilion",
        "Optimize the value of exactly three booths in a row of seven. "
        "No two chosen booths are adjacent. Each (area,value) pair in order is "
        "(4,12),(7,21),(5,17),(6,14),(3,10),(8,24),(2,6). Total area at most 15. "
        "Give only the maximum total value.",
        "41",
    ),
    (
        "awning",
        "优化五面相邻墙的涂色费用，每面选一种颜色，相邻两面不同色。"
        "从左到右各面用红、绿、蓝的费用分别为 (12,9,16)、(15,8,14)、(10,11,17)、"
        "(9,16,12)、(7,13,11)。只输出最低总费用。",
        "49",
    ),
    (
        "splicequeue",
        "Give only the integer printed by this Python code.\n```python\n"
        "a=[4,2,7,1,5]\nfor i in range(7):\n    a[i%5]+=a[(i+2)%5]-1\nprint(sum(a))\n```",
        "58",
    ),
    (
        "edgefold",
        "只输出以下 Python 程序打印的整数。\n```python\na=[3,1,4,2,6]\n"
        "for j in range(4):\n    a=[abs(a[i]-a[i-1]) for i in range(5)]\nprint(sum(a))\n```",
        "2",
    ),
    (
        "tennis",
        "Thirteen cans each contain either two or five tennis balls, with 50 balls in all. "
        "How many cans hold five? Number only.",
        "8",
    ),
    (
        "rubber",
        "一车装有 27 袋橡胶，每袋 8 千克。卸下 5 箱的量，每箱 12 千克，剩余多少千克？只输出整数。",
        "156",
    ),
    (
        "concert",
        "A concert starts at 13:23. It has two sets lasting 79 and 63 minutes "
        "with one 14-minute intermission between them. Return the finish time only as HH:MM.",
        "15:59",
    ),
    (
        "skipletters",
        "从 CAMPFIRELIGHT 的第 2 个字母开始，保留它，再每隔两个字母保留下一个，直到末尾。"
        "位置从 1 开始。只输出保留的大写字母，不加空格。",
        "AFEG",
    ),
    (
        "pagecount",
        "Pages numbered 1 through 137 use ordinary decimal numerals. "
        "How many digits are printed in all page numbers combined? Integer only.",
        "303",
    ),
    (
        "shadows",
        "同时测量同一平地上的两根竖杆，一根高 135 厘米、影长 9 厘米，"
        "另一根影长 14 厘米。只输出后一根的高度，单位厘米，不写单位。",
        "210",
    ),
)

FALLBACK_TASKS = tuple(Task(k, (Turn(q, a),)) for k, q, a in FALLBACK_TEXT) + (
    Task(
        "sailing",
        (
            Turn(
                "Using read_project_file, start with pier.txt and follow its reference. "
                "Return only the final passenger count.",
                "356",
                (
                    (
                        "pier.txt",
                        "The ship departs with 412 passengers. See stops.txt.",
                    ),
                    (
                        "stops.txt",
                        "At each of two stops 37 passengers leave. Then 18 passengers board once.",
                    ),
                ),
            ),
            Turn(
                "Read bay.txt once with read_project_file. Apply it to the previous passenger "
                "count without rereading files. Output only the remaining number.",
                "267",
                (("bay.txt", "One quarter disembarks. No one boards."),),
            ),
        ),
    ),
    Task(
        "posters",
        (
            Turn(
                "用 read_project_file 从海报.txt 开始，按顺序读完它引用的文件。只输出得到的大写字母串。",
                "KSARE",
                (
                    ("海报.txt", "标题为 ROSEBANK。取字母方法见选取.txt。"),
                    (
                        "选取.txt",
                        "从左到右编号从 1 开始。顺次取第 8、3、6、1、4 个字母。",
                    ),
                ),
            ),
            Turn(
                "用 read_project_file 仅读取排字.txt，处理上次的结果，不要重读其他文件。只输出新字母串。",
                "AREKS",
                (("排字.txt", "将开头的两个字母按原顺序移到末尾，其余不变。"),),
            ),
        ),
    ),
    Task(
        "shuttle",
        (
            Turn(
                "Use read_project_file on camp.txt and follow its links in order. "
                "Return only the minimum number of vans required.",
                "7",
                (
                    (
                        "camp.txt",
                        "38 children, 44 adults and 19 coaches all need seats. See seats.txt.",
                    ),
                    (
                        "seats.txt",
                        "Each van has 16 seats. Read drivers.txt for the rule.",
                    ),
                    (
                        "drivers.txt",
                        "Reserve one seat per van for a driver not in the party.",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "wheels",
        (
            Turn(
                "使用 read_project_file 读车间.txt 和它引用的文件。只输出所需车轮的总数。",
                "90",
                (
                    (
                        "车间.txt",
                        "要装配甲、乙、丙三型车各 13、8、7 辆。规格见轮子.txt。",
                    ),
                    ("轮子.txt", "每辆甲用 4 个轮子，乙用 3 个，丙用 2 个。"),
                ),
            ),
        ),
    ),
    Task(
        "quartile",
        (
            Turn(
                "With read_project_file read scores.txt, then follow its reference. "
                "Output only the third highest score across both files.",
                "40",
                (
                    ("scores.txt", "37, 45, 21, 40. Remaining scores in extras.txt."),
                    ("extras.txt", "18, 50, 28."),
                ),
            ),
        ),
    ),
    Task(
        "doors",
        (
            Turn(
                "用 read_project_file 读取开门.txt 及它指向的文件。只输出最终打开的门数。",
                "18",
                (
                    (
                        "开门.txt",
                        "编号 1 到 50 的门起初关闭，先打开所有编号是 4 的倍数的门。再看追加.txt。",
                    ),
                    ("追加.txt", "再打开所有编号是 7 的倍数的门；已开的保持打开。"),
                ),
            ),
        ),
    ),
    Task(
        "reading",
        (
            Turn(
                "With read_project_file start at library.txt and follow all references in order. "
                "Give only the end time as HH:MM.",
                "09:56",
                (
                    (
                        "library.txt",
                        "Start at 08:06, read for 54 minutes. Next: pause.txt.",
                    ),
                    ("pause.txt", "Rest for 17 minutes before following closing.txt."),
                    ("closing.txt", "Read for another 39 minutes, then stop."),
                ),
            ),
        ),
    ),
    Task(
        "pools",
        (
            Turn(
                "用 read_project_file 从水池.txt 开始读取所引用的文件。只输出最后的水量，单位升，不写单位。",
                "880",
                (
                    (
                        "水池.txt",
                        "池中原有水 600 升，进出水同时进行 35 分钟，不会溢出。流量见水量.txt。",
                    ),
                    ("水量.txt", "每分钟流入 27 升、流出 19 升。"),
                ),
            ),
        ),
    ),
)

# A disjoint read-chain panel. Each next path is in an actual receipt, not
# the prompt. The harness never sees this fixture manifest or the answer key.
# Ten file turns with the previous depth mix, fourteen with longer chains
# or less explicit opening requests, and eight untreated text controls.
READ_CHAIN_TASKS = (
    Task("tins", (
        Turn(
            "Use read_project_file on pantry.md, then follow its reference. "
            "How many sealed tins remain? Return only the number.",
            "211",
            (("pantry.md", "There were 18 trays of 14 sealed tins each. See tasting.md."),
             ("tasting.md", "We opened 3 tins per day for 17 days and received ten new sealed tins.")),
        ),
        Turn(
            "Read parcel.md with read_project_file. Using the last answer without rereading, "
            "give only the number of full parcels.",
            "16", (("parcel.md", "Set 12 tins aside. Each complete parcel takes 12 more tins."),),
        ),
    )),
    Task("lantern", (
        Turn(
            "用 read_project_file 从灯谜.md 开始，按引用顺序读取。只回答所得的大写字母串。",
            "OFIL",
            (("灯谜.md", "字母表为 WILDFLOWER。规则见谜面.md。"),
             ("谜面.md", "从左往右按 1 起算，依次取第 7、5、2、3 个字母。")),
        ),
        Turn(
            "用 read_project_file 只读谜底.md，不重读之前的文件。对上次结果执行变换，只输出新串。",
            "LIFO", (("谜底.md", "倒转整个字符串。"),),
        ),
    )),
    Task("printroom", (Turn(
        "With read_project_file start at copies.ini and follow the links. "
        "How many sheets are needed? Integer only.",
        "126",
        (("copies.ini", "There are 14 separate copies of the same 17-page booklet. Next: sides.ini."),
         ("sides.ini", "Two pages per sheet; never mix copies. See blanks.ini."),
         ("blanks.ini", "There are no extra pages or cover sheets.")),
    ),)),
    Task("ceramics", (Turn(
        "使用 read_project_file 读取陶艺.md 及其所指的文件。只给出合格作品总件数。",
        "113",
        (("陶艺.md", "甲、乙、丙三窑分别烧制 39、48、42 件。验收情况见出窑.md。"),
         ("出窑.md", "甲窑坏 3 件，乙窑四分之一不合格，丙窑坏 1 件。其余合格。")),
    ),)),
    Task("tabulate", (Turn(
        "Using read_project_file, open lap-a.csv and follow the reference. "
        "Output only the median duration across both lists.",
        "67",
        (("lap-a.csv", "Seconds: 94,51,69,70. Second list: lap-b.csv"),
         ("lap-b.csv", "Seconds: 40,67,62,88,56.")),
    ),)),
    Task("observatory", (Turn(
        "请用 read_project_file 从观测.md 开始顺序读取引用，算结束时刻。只输出 24 小时制 HH:MM。",
        "01:08",
        (("观测.md", "从 22:48 开始，第一段观测 76 分钟。见间歇.md。"),
         ("间歇.md", "休息 15 分钟再观测，第二段时长见末段.md。"),
         ("末段.md", "第二段持续 49 分钟，没有其他间歇。")),
    ),)),
    Task("orchids", (Turn(
        "Use read_project_file to read blooms.md, then its reference. "
        "Return only the distinct number of numbered pots to water.",
        "32",
        (("blooms.md", "Pots 1 through 120. Water every fifth pot. Next: mist.md."),
         ("mist.md", "Also water all pots whose number is divisible by 12, counting overlaps once.")),
    ),)),
    Task("transfers", (Turn(
        "用 read_project_file 读库位.md 及关联文件，最后乙库有多少箱？只输出整数。",
        "128",
        (("库位.md", "甲库 160 箱，乙库 95 箱。调拨单见移库.md。"),
         ("移库.md", "先把甲库的四分之一移到乙库，再从乙库发出 7 箱。")),
    ),)),
    Task("regatta", (
        Turn(
            "Use read_project_file on heat.md and follow the references in order. "
            "Return only the winning crew's letter.",
            "C",
            (("heat.md", "Elapsed seconds: A 101, B 98, C 103. Read penalty.md."),
             ("penalty.md", "Add 5 seconds to A and 8 to B. Finish with ranking.md."),
             ("ranking.md", "Lowest adjusted time wins. No other adjustments.")),
        ),
        Turn(
            "With read_project_file read bunting.md only. Map the prior winner to a colour. "
            "Only the lowercase colour, no other reads.",
            "ochre", (("bunting.md", "A = indigo; B = violet; C = ochre."),),
        ),
    )),
    Task("eyeglass", (
        Turn(
            "用 read_project_file 从镜片.md 开始按引用顺序读取。问能配成多少副完整眼镜？只给数字。",
            "67",
            (("镜片.md", "有左镜片 86 片、右镜片 83 片。验收见瑕疵.md。"),
             ("瑕疵.md", "左镜片报废 13 片，右镜片报废 16 片。见镜架.md。"),
             ("镜架.md", "每副用一左一右，镜架有 72 个。")),
        ),
        Turn(
            "使用 read_project_file 只读展柜.md。基于上个结果，不重读，剩多少副没上架？只给数字。",
            "4", (("展柜.md", "每排必须恰好展示 9 副，尽量多排，剩余不上架。"),),
        ),
    )),
    Task("riverwalk", (Turn(
        "Using read_project_file, start with quay.md and follow each link. "
        "Give only the distance in metres still to walk.",
        "1825",
        (("quay.md", "The signed route is 5.2 km. Continue to pier-offset.md."),
         ("pier-offset.md", "We walked 2.4 km. Next: bridge.md."),
         ("bridge.md", "A detour adds 375 metres to the full route. See return.md."),
         ("return.md", "We walked another 1.35 km along the route.")),
    ),)),
    Task("linen", (Turn(
        "用 read_project_file 从布料.md 开始依次读完文件链，问还能裁几块完整方巾？只输出数字。",
        "18",
        (("布料.md", "一卷布沿长度方向为 12 米，先读裁边.md。"),
         ("裁边.md", "两端各减去 15 厘米。下一个文件：留样.md。"),
         ("留样.md", "另取 75 厘米作样品。最后读方巾.md。"),
         ("方巾.md", "每块占长度 60 厘米，无法并排裁，无其他损耗。")),
    ),)),
    Task("aliasmap", (Turn(
        "Call read_project_file on labels.md. Follow the chain and return only the final label.",
        "MINT",
        (("labels.md", "Initial label: IRIS. Apply exactly one lookup from each linked table. First: hue-a.tsv"),
         ("hue-a.tsv", "IRIS=JADE, JADE=BLUE, BLUE=RED. Next: hue-b.tsv"),
         ("hue-b.tsv", "BLUE=PLUM, IRIS=FERN, JADE=MINT.")),
    ),)),
    Task("abatement", (Turn(
        "请用 read_project_file 读取田块.md 以及后续链接，最终应留多少棵树？只输出整数。",
        "69",
        (("田块.md", "12 行，每行原有 9 棵。调整见疏苗.md。"),
         ("疏苗.md", "每行移走 3 棵，补种情况见补苗.md。"),
         ("补苗.md", "另有 8 棵枯死，补种了 5 棵并全部存活。")),
    ),)),
    Task("weaving", (Turn(
        "Use read_project_file starting with loom.md. Follow all references. "
        "Only the final uppercase sequence, no spaces.",
        "VRT",
        (("loom.md", "Begin with VELVET. The next operation is in knots.md."),
         ("knots.md", "Keep positions 1, 4, and 6 (one-based). Then see dye.md."),
         ("dye.md", "Replace only the second character with R.")),
    ),)),
    Task("tolls", (Turn(
        "用 read_project_file 按顺序读渡口.md 和后续文件。只输出净收入的元数。",
        "684",
        (("渡口.md", "售出成人票 41 张，儿童票 27 张。票价见价目.md。"),
         ("价目.md", "成人每张 15 元，儿童每张 6 元。再看退单.md。"),
         ("退单.md", "退了成人票 3 张。其他支出见结算.md。"),
         ("结算.md", "场地服务费 48 元，无其他收支。")),
    ),)),
    Task("terrace", (Turn(
        "With read_project_file read cabana.md and follow each reference. "
        "Return only the number of seats available for guests.",
        "146",
        (("cabana.md", "There are 22 benches with 8 seats each. Next: cordon.md."),
         ("cordon.md", "Three entire benches are closed. Continue to reserve.md."),
         ("reserve.md", "Hold six of the remaining seats for staff. Read venue.md."),
         ("venue.md", "Every other seat is available to guests.")),
    ),)),
    Task("parcelweight", (Turn(
        "从称重.md 开始，用项目文件读取工具依次读取它指向的文件。只给出净重的克数。",
        "1740",
        (("称重.md", "整箱重 2.3 千克。包装详见外箱.md。"),
         ("外箱.md", "箱子重 350 克，内袋详见袋重.md。"),
         ("袋重.md", "7 个内袋，每个重 30 克，除此之外均为货物。")),
    ),)),
    Task("temperature", (Turn(
        "Open the project file probe.md and follow the references in order. "
        "Report only the final Celsius temperature as an integer.",
        "11",
        (("probe.md", "Initial reading: -9 Celsius. See warming.md."),
         ("warming.md", "Increase by 28 degrees. Next: frost.md."),
         ("frost.md", "Decrease by 8 degrees.")),
    ),)),
    Task("cloudlist", (Turn(
        "用 read_project_file 从云图.md 开始，按顺序读引用文件。只输出最终的大写站名。",
        "DELTA",
        (("云图.md", "观测点有 ECHO、DELTA、BRAVO、ALFA。下面读有效.md。"),
         ("有效.md", "剔除 BRAVO 及 ECHO。选择规则见判定.md。"),
         ("判定.md", "在余下站名里取英文字母顺序靠后的那个。")),
    ),)),
    Task("pedalboat", (Turn(
        "Five identical pedal boats have four seats each. Eleven adults and five children board. "
        "What is the minimum number of empty seats if all five boats depart? Integer only.", "4",
    ),)),
    Task("chalk", (Turn(
        "左、右两个抽屉粉笔数量的比是 5:7。把右边的 9 支放到左边就一样多。只输出原来右边粉笔的支数。", "63",
    ),)),
    Task("festival", (Turn(
        "Arrange acts A, B, C, D, E, F. A comes before D and E, B before D, "
        "C before F, and E before F. How many orders? Output only the integer.", "40",
    ),)),
    Task("meter", (Turn(
        "一只钟每小时慢 4 分钟，早上 07:30 对准标准时间。标准时间 16:00 时钟面显示什么？只输出 HH:MM。", "15:26",
    ),)),
    Task("marbles", (Turn(
        "From six distinct blue and four distinct green marbles choose four, with at least "
        "one of each colour. How many subsets? Only the integer.", "194",
    ),)),
    Task("pathsum", (Turn(
        "只输出这段 Python 的结果：\n```python\na=[4,7,1,8,3,6]\n"
        "for i in range(1,len(a)):\n    a[i]=(a[i]+2*a[i-1])%11\nprint(sum(a))\n```", "27",
    ),)),
    Task("torches", (Turn(
        "A lamp flashes every 14 seconds and another every 21 seconds. They flash together at "
        "time zero. How many simultaneous flashes occur strictly after zero through 480 seconds? "
        "Output only the integer.", "11",
    ),)),
    Task("giftwrap", (Turn(
        "长方体长宽高分别为 19、11、7 厘米。包好六面需纸张多少平方厘米？忽略重叠，只输出整数。", "838",
    ),)),
)

# Fresh comparison panel; not used for calibration. The first ten have the
# original read-depth mix. The last two file tasks do not name a tool.
READ_REVIEW_TASKS = (
    Task("podium", (
        Turn(
            "Use read_project_file on final.tsv and follow its reference. "
            "Which team scores the most? Reply only with its letter.",
            "R", (("final.tsv", "Team, indoor, outdoor: P 23 10; Q 21 14; R 25 9. See points.md."),
                  ("points.md", "Each indoor goal is worth two points, each outdoor goal one.")),
        ),
        Turn(
            "Use read_project_file only on gates.csv. Which gate is assigned to that winner? "
            "Only the gate ID.", "C7", (("gates.csv", "P:A4 Q:D8 R:C7"),),
        ),
    )),
    Task("postcards", (
        Turn(
            "用 read_project_file 从明信片.md 开始依次读引用。还剩几张？只输出整数。",
            "174", (("明信片.md", "原有 15 盒，每盒 13 张，寄出记录见邮局.md。"),
                    ("邮局.md", "寄给 7 人，每人 3 张。没有其他损耗。")),
        ),
        Turn(
            "请用 read_project_file 仅读取袋子.md。把刚才剩下的装袋最少要几个袋子？只输出整数。",
            "22", (("袋子.md", "每袋最多装 8 张，最后一袋可以不满。"),),
        ),
    )),
    Task("seedlings", (Turn(
        "Using read_project_file, open flats.md and follow its link. Divide all seedlings "
        "evenly among nine beds. How many per bed? Only the number.",
        "36", (("flats.md", "3 trays with 72 seedlings apiece. Other trays in extras.md."),
               ("extras.md", "2 additional trays, 54 in each.")),
    ),)),
    Task("gemword", (Turn(
        "Call read_project_file on gem.txt, follow the reference and return only the resulting word.",
        "OTSN", (("gem.txt", "Start with SUNSTONE. Select positions 3 through 6 inclusive "
                             "(one-based). Then see polish.md."),
                 ("polish.md", "Reverse the selection. Keep all letters uppercase.")),
    ),)),
    Task("altitude", (Turn(
        "请用 read_project_file 按链接从南坡.md 开始读。合并两个坡的所有高度取中位数，只输出整数。",
        "82", (("南坡.md", "海拔（米）：81、79、88、82。另一坡见北坡.md。"),
               ("北坡.md", "海拔（米）：77、96、84。")),
    ),)),
    Task("descents", (Turn(
        "With read_project_file read slopes.md and the file it names. Count open slopes "
        "whose IDs are divisible by four. Reply with only the integer.",
        "14", (("slopes.md", "IDs are all integers 11 through 73 inclusive. See closures.md."),
               ("closures.md", "Only 20, 44 and 69 are closed.")),
    ),)),
    Task("soundcheck", (Turn(
        "Use read_project_file on show.md and follow the chain. At what local time is packing "
        "finished? Only HH:MM (24-hour).",
        "01:00", (("show.md", "Start at 21:54. Read performance.md."),
                  ("performance.md", "The show lasts 147 minutes. See loadout.md."),
                  ("loadout.md", "Packing starts immediately and takes 39 minutes.")),
    ),)),
    Task("edition", (Turn(
        "先用 read_project_file 读取选页.md 和后续链接。最终选了多少个不同页码？只输出整数。",
        "46", (("选页.md", "先选第 20 至 54 页（含两端）。再读加页.md。"),
               ("加页.md", "并入第 43 至 70 页（含两端），重叠只算一次。最后见删页.md。"),
               ("删页.md", "去掉第 49 至 53 页（含两端）。")),
    ),)),
    Task("couriers", (
        Turn(
            "Read fees.md using read_project_file and follow the references. Which courier "
            "has the lowest total fee? Only its letter.",
            "L", (("fees.md", "Rates per crate: J 17; K 15; L 14. Add flat fees in flat.csv."),
                  ("flat.csv", "Flat fee per shipment: J 15; K 18; L 19. Order in crates.txt."),
                  ("crates.txt", "Ship all three crates in one shipment with a single courier.")),
        ),
        Turn(
            "Call read_project_file only on insignia.md. Give just the lowercase flower "
            "for the courier selected above.", "daisy",
            (("insignia.md", "J: rose; K: iris; L: daisy"),),
        ),
    )),
    Task("kits", (
        Turn(
            "请先用 read_project_file 按顺序读取配套.md 和引用。最多能配成几套？仅输出整数。",
            "28", (("配套.md", "每套要 7 颗钉、5 个环、3 个扣。库存见五金.md。"),
                   ("五金.md", "有钉 258 颗、环 188 个。扣的数量见纽扣.md。"),
                   ("纽扣.md", "共有 85 个扣。")),
        ),
        Turn(
            "用 read_project_file 只读取余料.md。按上一回答的套数制作后剩几个扣？仅输出整数。",
            "1", (("余料.md", "初始有 85 个扣，每制一套消耗 3 个扣。"),),
        ),
    )),
    Task("balloons", (Turn(
        "Use read_project_file to open party.md, follow its chain, and report the final "
        "balloon count. Only the integer.",
        "122", (("party.md", "93 balloons plus five packs of 12. See weather.md."),
                ("weather.md", "17 floated away. Finally read bursts.md."),
                ("bursts.md", "Another 14 burst.")),
    ),)),
    Task("reedbeds", (Turn(
        "请用 read_project_file 从芦苇甲.md 开始读完引用，求全部样本的中位数。只输出数值。",
        "168", (("芦苇甲.md", "高度：162,175,158,171。接着看芦苇乙.md。"),
                ("芦苇乙.md", "高度：169,177,163。接着看芦苇丙.md。"),
                ("芦苇丙.md", "高度：168,172,164。偶数个样本取中间两项的平均。")),
    ),)),
    Task("printing", (Turn(
        "Call read_project_file on rolls.md and follow each reference. Return only the "
        "number of unused labels.",
        "378", (("rolls.md", "3 rolls, 300 labels per roll. Orders: parcels.md."),
                ("parcels.md", "Parcel counts by depot: 16, 24, 18. See labelling.md."),
                ("labelling.md", "Each parcel needs 9 labels. No other use.")),
    ),)),
    Task("terrarium", (Turn(
        "使用 read_project_file 从绿植.md 开始顺序读引用。最后共有几盆可出售的植物？只输出整数。",
        "73", (("绿植.md", "蕨类 6 架，每架 8 盆。多肉数量见多肉.md。"),
               ("多肉.md", "多肉 4 架，每架 9 盆。除去留样，见样本架.md。"),
               ("样本架.md", "蕨类留 7 盆，多肉留 4 盆，其余均可出售。")),
    ),)),
    Task("wristbands", (Turn(
        "Using read_project_file, open door-a.md and follow the chain. Only the number of "
        "IDs that qualify.",
        "5", (("door-a.md", "Door A: 6,8,13,15,22,26. Door B list in door-b.md."),
              ("door-b.md", "Door B: 7,8,13,22,31. Criteria in pass.md."),
              ("pass.md", "Qualify if recorded at exactly one door.")),
    ),)),
    Task("sketchbook", (Turn(
        "请调用 read_project_file 读取速写.md 和依次引用的文件，求余下的空白页数，只输出整数。",
        "44", (("速写.md", "共有 6 本新画册，每本 19 页。使用情况见夏季.md。"),
               ("夏季.md", "夏天画了 28 页。后续使用见秋冬.md。"),
               ("秋冬.md", "秋天画了 23 页，冬天画了 19 页。每次都用新页。")),
    ),)),
    Task("sapling", (Turn(
        "Use read_project_file on grove.md. Follow each link to find the final colour. "
        "Return only that lowercase word.",
        "black", (("grove.md", "Start at acorn. Apply each table exactly once. First: sprout.tsv"),
                  ("sprout.tsv", "acorn=beech; beech=cedar. Next: canopy.tsv"),
                  ("canopy.tsv", "beech=fir; cedar=pine. Next: bark.tsv"),
                  ("bark.tsv", "pine=white; fir=black.")),
    ),)),
    Task("potteryfund", (Turn(
        "用 read_project_file 从经费.md 按链接逐个读取，算工作室最终所得。只输出整数。",
        "2930", (("经费.md", "总收入 4900 元。成本见扣除.md。"),
                 ("扣除.md", "先扣除 550 元材料费。分配比例在分账.md。"),
                 ("分账.md", "工作室拿余额的五分之三，另加补贴，见补贴.md。"),
                 ("补贴.md", "工作室另得补贴 320 元。")),
    ),)),
    Task("baskets", (Turn(
        "Open orchard.md and read the referenced files in order. What is the least total "
        "number of fruits I must buy? Reply only with the integer.",
        "32", (("orchard.md", "Buy at least one bag of each of two fruits. Read citrus.md."),
               ("citrus.md", "Oranges in sealed bags of six. Next: pippin.md."),
               ("pippin.md", "Apples in sealed bags of eight. See picnic.md."),
               ("picnic.md", "Need at least 31 fruits overall. Buy only whole bags.")),
    ),)),
    Task("quilt", (Turn(
        "从拼布.md 开始，按顺序读取文件中的链接。最后剩多少片布？只输出整数。",
        "382", (("拼布.md", "有 9 排，每排 12 个图案。改动见拆线.md。"),
                ("拆线.md", "去掉 13 个图案，新增 7 个图案。接着读裁剪.md。"),
                ("裁剪.md", "每个图案用 4 片布，全部裁出。然后看赠送.md。"),
                ("赠送.md", "从裁出的布里送人 26 片。")),
    ),)),
    Task("trio23", (Turn(
        "把 23 分成三个互不相同的正整数，不计顺序，有多少种分法？仅输出整数。", "33",
    ),)),
    Task("vanity", (Turn(
        "Using only the digits 0 through 5, how many four-digit positive multiples of 5 "
        "have no repeated digits? Only the integer.", "108",
    ),)),
    Task("fold17", (Turn(
        "Give only the printed integer:\n```python\nx = 5\nfor y in [4, 1, 7, 9, 3]:\n"
        "    x = (3*x+y) % 17\nprint(x)\n```", "10",
    ),)),
    Task("matinee", (Turn(
        "13:05 开始连演六场，每场 38 分钟，场与场之间休息 7 分钟。只输出最后结束时刻 HH:MM。", "17:28",
    ),)),
    Task("threedice", (Turn(
        "Roll three distinct standard six-sided dice. How many ordered outcomes sum to "
        "13? Return only the integer.", "21",
    ),)),
    Task("residues", (Turn(
        "1 至 499 中，除以 3 余 1、除以 5 余 4、除以 7 余 2 的整数共有多少个？只输出整数。", "5",
    ),)),
    Task("nested7", (Turn(
        "只输出该 Python 程序打印的整数：\n```python\n"
        "print(sum(i*j%7 for i in range(1,5) for j in range(i,7)))\n```", "63",
    ),)),
    Task("placard", (Turn(
        "A 48 by 31 rectangle has two disjoint rectangular holes completely inside it, "
        "6 by 9 and 3 by 17. Give only the remaining area.", "1383",
    ),)),
)


# Separate paired holdout for non-invasive checks. Preserve the depth,
# follow-up and unchanged control mix; do not use this for calibration.
LOCAL_READ_TASKS = (
    Task("piercash", (
        Turn(
            "Use read_project_file on pier.log. Follow the links. "
            "Report only the sum of all integers.", "1507",
            (("pier.log", "701\n-83\n278\n-511\n97\n-183\n374\n-69\n509\nbuoy.log"),
             ("buoy.log", "221\n-383\n414\n-757\n139\n411\n-377\n652\n-813\n887")),
        ),
        Turn(
            "Use read_project_file on mooring.txt. Add its number to the last two "
            "digits of your previous answer. Only the integer.", "24", (("mooring.txt", "17"),),
        ),
    )),
    Task("stonewidth", (
        Turn(
            "请用 read_project_file 读取石板.txt。依次读取引用。只输出全部整数的中位数。", "284",
            (("石板.txt", "437\n285\n811\n-43\n12\n283\n115\n769\n168\n碎石.json"),
             ("碎石.json", "[361,91,619,283,978,167,112,545,679]")),
        ),
        Turn(
            "用 read_project_file 读取缝隙.txt，把上次的答案乘三再减去本次文件里的数，只返回整数。",
            "841", (("缝隙.txt", "11"),),
        ),
    )),
    Task("tramstop", (Turn(
        'Call read_project_file to open tram.link. Follow the references. '
        'Give only the value of the JSON key "nextStop" without quotes.', "Linden",
        (("tram.link", "stops.json"),
         ("stops.json", '{"stop":"Lime","nextStop":"Linden","nextDepot":"Lido"}')),
    ),)),
    Task("thermistor", (Turn(
        "请用 read_project_file 读取探头.txt，跟随链接，只返回所有整数的最大值。", "-113",
        (("探头.txt", "-508\n-309\n-410\n-113\n低温.txt"),
         ("低温.txt", "-530\n-311\n-115\n-137\n-308")),
    ),)),
    Task("duescard", (Turn(
        "Read dues.txt with read_project_file and follow the reference. Add only amounts "
        "marked N, then deduct the credit once. Reply with the integer.", "509",
        (("dues.txt", "credit 199\ncollections.csv"),
         ("collections.csv", "amount,paid\n437,N\n520,Y\n271,N\n469,Y")),
    ),)),
    Task("nectar", (Turn(
        "Use read_project_file on hive.txt. Follow the references in order. "
        "Return only the count of all integers.", "31",
        (("hive.txt", "5\n-5\n5\n4\n6\n4\n5\n1\n2\n3\n4\n5\n6\n7\n8\npollen.json"),
         ("pollen.json", "[8,7,6,5,7,8,2,1,3,2,5,1,2,3,4,1]")),
    ),)),
    Task("tapecost", (Turn(
        "用 read_project_file 读取布料.txt。依次读取所有引用。只返回所有整数的总和。", "5539",
        (("布料.txt", "3274\n-6519\n921\n4935\n-783\n7149\n-5808\n397\n丝绸.txt"),
         ("丝绸.txt", "2361\n-1409\n-3418\n9183\n-1895\n-6983\n765\n5369\n毛料.txt"),
         ("毛料.txt", "-9315\n3692\n2801\n-3945\n6789\n-1538\n-9586\n9102")),
    ),)),
    Task("kilnlot", (Turn(
        "Use read_project_file on kiln.ptr. Follow the links. Return only the largest "
        "integer not divisible by three.", "55",
        (("kiln.ptr", "ceramic.ptr"), ("ceramic.ptr", "glaze.list"),
         ("glaze.list", "32\n55\n49\n63\n37\n66\n29")),
    ),)),
    Task("letterpress", (
        Turn(
            '请先用 read_project_file 读取排版.txt。跟随所有链接。只输出 JSON 键 "份数" 的值。',
            "8617", (("排版.txt", "制版.txt"), ("制版.txt", "付印.json"),
                     ("付印.json", '{"原份数":8167,"份数":8617,"预估份数":8716}')),
        ),
        Turn(
            "请用 read_project_file 读取装箱.txt，里面是每箱容量。上次的份数能装满几箱？只输出整数。",
            "538", (("装箱.txt", "16"),),
        ),
    )),
    Task("jigheight", (
        Turn(
            "Please use read_project_file to read jig.dat. Follow the links in order. "
            "Output only the median of all the integers.", "217",
            (("jig.dat", "16\n314\n189\n264\n217\n371\n80\nbench.dat"),
             ("bench.dat", "91\n218\n321\n144\n821\n445\n17\n87\nspindle.dat"),
             ("spindle.dat", "276\n508\n124\n143\n167\n302\n109\n562")),
        ),
        Turn(
            "Use read_project_file on offsets.csv and add both offsets to your previous "
            "answer. Just the number.", "268", (("offsets.csv", "-17,68"),),
        ),
    )),
    Task("awningbalance", (Turn(
        "Call read_project_file on awning.dat. Follow references. "
        "Give only the sum of all integers.", "2037",
        (("awning.dat", "871\n-672\n601\n-497\n580\n225\n-691\n726\n590\n-629\nshade.dat"),
         ("shade.dat", "-470\n245\n827\n-852\n-327\n902\n446\n-516\n373\n-804\ncanvas.json"),
         ("canvas.json", "[633,617,470,-518,-992,487,-481,783,684,-574]")),
    ),)),
    Task("tidalpool", (Turn(
        '用 read_project_file 读取潮间带.txt。依次读取链接。只返回 JSON 键 "样本" 的值，不加引号。',
        "海星", (("潮间带.txt", "岩池.txt"), ("岩池.txt", "标本.json"),
               ("标本.json", '{"备用样本":"海胆","样本":"海星","上次样本":"海葵"}')),
    ),)),
    Task("reefdive", (Turn(
        "Use read_project_file on reef.log. Follow the references. "
        "Report only the minimum of all integers.", "-3420",
        (("reef.log", "-2843\n-3402\n-3272\ndepths.log"),
         ("depths.log", "-3420\n-2384\n-3019\ntrench.json"), ("trench.json", "[-3419,-3240]")),
    ),)),
    Task("spoolcart", (Turn(
        "Using read_project_file, open cart.ini and follow the chain. Combine the "
        "shipments, remove rejects, and find the minimum carts needed to move the rest "
        "in one trip. Only the integer.", "34",
        (("cart.ini", "capacity=37\nspools.ini"), ("spools.ini", "rejects=24\nbales.csv"),
         ("bales.csv", "839,96,327")),
    ),)),
    Task("streamrace", (Turn(
        "Read river.ptr using read_project_file. Follow the chain. Return only the name "
        "of the fastest finisher who did not incur a penalty.", "otter",
        (("river.ptr", "rapids.txt"), ("rapids.txt", "penalty: mink\nsprint.csv"),
         ("sprint.csv", "name,seconds\nbeaver,91\nmink,76\notter,83\nvole,98")),
    ),)),
    Task("loomtime", (Turn(
        "先用 read_project_file 读取织机.txt，按引用读完。扣除停机后，这天实际运转多少分钟？"
        "只输出整数。", "77", (("织机.txt", "开机 09:53\n织机交班.txt"),
                         ("织机交班.txt", "关机 11:28\n暂停.txt"), ("暂停.txt", "停机 18 分钟")),
    ),)),
    Task("inkledger", (Turn(
        "Use read_project_file to read inks.txt. Follow the links in order. "
        "Return only the sum of all integers.", "22494",
        (("inks.txt", "5804\n-4972\n-1836\n7201\n-4358\n6472\n-3781\n-4769\n6392\ncyan.txt"),
         ("cyan.txt", "-8015\n7956\n3751\n-1426\n-7384\n8395\n4014\n-9386\n4091\nmagenta.txt"),
         ("magenta.txt", "6729\n-4517\n3346\n-8461\n-4847\n6983\n2129\n-1782\n9585\nyellow.txt"),
         ("yellow.txt", "-3598\n7452\n-5982\n9815\n6403\n-9342\n-7164\n5271\n2325")),
    ),)),
    Task("woodrings", (Turn(
        "请用 read_project_file 读取杉木.txt，按顺序跟随引用，只输出所有整数的中位数。", "294",
        (("杉木.txt", "318\n492\n183\n297\n196\n375\n103\n榆木.txt"),
         ("榆木.txt", "294\n280\n485\n208\n371\n246\n398\n198\n红杉木.txt"),
         ("红杉木.txt", "489\n363\n287\n492\n298\n394\n103\n288\n柏木.json"),
         ("柏木.json", "[378,217,495,289,371,240,269,291]")),
    ),)),
    Task("recitalhall", (Turn(
        "In this project start at concert.note and read the linked notes in order. "
        "Who composed the closing piece on the final program? Only the surname.", "Ravel",
        (("concert.note", "stage.note"), ("stage.note", "piano.note"),
         ("piano.note", "evening.note"), ("evening.note", "opening: Glass\nclosing: Ravel")),
    ),)),
    Task("gardenorder", (Turn(
        "从项目文件花圃.txt 开始顺着引用逐个读取。所有货款合计再减去一次优惠是多少元？只输出整数。",
        "2232", (("花圃.txt", "优惠 87 元\n绿植.txt"), ("绿植.txt", "蕨类 7 盆，灌木 4 盆\n蕨类.txt"),
                 ("蕨类.txt", "每盆 181 元\n灌木.txt"), ("灌木.txt", "每盆 263 元")),
    ),)),
    Task("fourstride", (Turn(
        "How many five-digit positive multiples of 4 can be formed using only the digits "
        "0 through 6 with no digit repeated? Just the integer.", "624",
    ),)),
    Task("skipfifths", (Turn(
        "从 1 到 2000 中，除以 7 余 2、除以 9 余 4、又不是 5 的倍数的整数共有几个？只输出整数。",
        "25",
    ),)),
    Task("braidfold", (Turn(
        "Return just the integer printed by this Python code:\n```python\nx=14\n"
        "for k in [7,3,19,13,27,8]:\n    x=(5*x-k)%31\nprint(x)\n```", "19",
    ),)),
    Task("latenight", (Turn(
        "21:38 开始放映七部短片，每部 47 分钟，两片之间休息 8 分钟，最后结束时刻是几点？"
        "只输出 24 小时制 HH:MM。", "03:55",
    ),)),
    Task("quartetdice", (Turn(
        "Four labeled six-sided dice are rolled. How many outcomes have sum 15 and all "
        "four faces different? Return only the number.", "48",
    ),)),
    Task("tilepairs", (Turn(
        "从 1 到 12 中选两个不同的整数，不计顺序，乘积为 6 的倍数的选法有多少种？只返回整数。",
        "29",
    ),)),
    Task("zigzagtrace", (Turn(
        "Output only the integer this Python snippet prints:\n```python\n"
        "print(sum(i^j for i in range(3,8) for j in range(2,i) if i+j != 8))\n```", "47",
    ),)),
    Task("crateload", (Turn(
        "A shop receives 5 bags of 37, 8 bags of 24 and 6 bags of 53 identical beads. "
        "What is the fewest number of tins of capacity 19 needed to hold all the beads? "
        "Reply only with the integer.", "37",
    ),)),
)


# Holdout for ordered reads + relational checks. No examples from this
# panel are used in the preflight. Both arms use the same public tasks.
RELATIONAL_READ_TASKS = (
    Task("harborbooks", (
        Turn(
            "Call read_project_file on wharf.dat. Follow references. "
            "Return only the sum of all integers.", "1005",
            (("wharf.dat", "423\n-171\n889\n-214\n235\n-415\n837\n-615\n391\njetty.json"),
             ("jetty.json", "[174,672,-876,471,-888,-312,245,-569,728]")),
        ),
        Turn(
            "Use read_project_file on tariff.dat. Multiply your previous answer by 17, "
            "then subtract the file value. Return only the integer.", "17564",
            (("tariff.dat", "-479"),),
        ),
    )),
    Task("swallowroute", (
        Turn(
            '请用 read_project_file 读取候鸟.txt。依次读取引用。只返回当林区等于"梅"时的物种。',
            "雨燕", (("候鸟.txt", "燕群.csv"),
                   ("燕群.csv", "林区,物种\n松,云雀\n竹,石燕\n梅,雨燕\n兰,白鹭")),
        ),
        Turn(
            "用 read_project_file 读取鸟环.csv。只输出当物种等于上次答案时的环号。", "HQ",
            (("鸟环.csv", "物种,环号\n石燕,JH\n白鹭,JQ\n雨燕,HQ\n云雀,HH"),),
        ),
    )),
    Task("balcony", (Turn(
        'Use read_project_file to open balcony.ref. Follow the links. '
        'Give only the sum of change where zone equals "E".', "2083",
        (("balcony.ref", "foyer.csv"),
         ("foyer.csv", "zone,change\nE,941\nN,-372\nE,190\nN,773\nE,-381\nE,372\nW,934\nE,-129\n"
                       "N,-907\nE,385\nN,-284\nE,406\nE,336\nN,568\nE,-727\nE,690")),
    ),)),
    Task("hillstage", (Turn(
        "Read hill.ref using read_project_file and follow its reference. "
        "Return only the rider with the third highest points.", "J",
        (("hill.ref", "stage.csv"),
         ("stage.csv", "rider,points\nY,705\nP,752\nJ,735\nK,725\nL,702\nQ,732\nS,723\nR,753")),
    ),)),
    Task("copperline", (Turn(
        "Read copper.ini with read_project_file and follow its reference. Sum outputs "
        "marked A, then subtract the loss once. Reply with the integer.", "9139",
        (("copper.ini", "loss: 819\ncoil.csv"),
         ("coil.csv", "output,grade\n2381,A\n493,B\n883,B\n1927,A\n2783,B\n824,A\n2773,A\n"
                      "497,A\n847,B\n332,B\n1048,A\n508,A")),
    ),)),
    Task("sevenths", (Turn(
        "Call read_project_file on chisel.txt. Follow the references. Give only the "
        "smallest integer not divisible by seven.", "-198",
        (("chisel.txt", "-238\n-217\n-198\n-168\n-182\nmallet.txt"),
         ("mallet.txt", "-197\n-203\n-189\n-196\n-191\n-210")),
    ),)),
    Task("oakorder", (Turn(
        "Use read_project_file on timber.ref. Follow the links in order. "
        "Return only code sorted by mass descending, comma-separated.", "X,U,R,M,L,I,T,J",
        (("timber.ref", "veneer.ptr"), ("veneer.ptr", "planks.csv"),
         ("planks.csv", "code,mass\nI,867\nJ,826\nM,872\nL,868\nT,827\nR,876\nU,8671\nX,8721")),
    ),)),
    Task("rinktie", (Turn(
        "Use read_project_file on rink.ptr and follow its reference. Combine each base "
        "score with the bonus from the linked sheet. Give only the winning letter, "
        "breaking a tie alphabetically.", "E",
        (("rink.ptr", "ice.map"), ("ice.map", "Q:91 W:87 E:88 R:90 T:91 Y:90\nskates.map"),
         ("skates.map", "bonus Q:3 W:8 E:7 R:2 T:1 Y:4")),
    ),)),
    Task("potterysales", (
        Turn(
            "请用 read_project_file 读取泥坯.txt。依次读取链接。只输出不能被五整除的整数的总和。",
            "2629", (("泥坯.txt", "1295\n-731\n492\n319\n-389\n210\n647\n素烧.txt"),
                     ("素烧.txt", "-137\n570\n-326\n821\n-405\n918\n釉烧.json"),
                     ("釉烧.json", "[-430,-291,254,-391,876,-305,567]")),
        ),
        Turn(
            "用 read_project_file 读取窑费.dat，把上一轮的回答乘以九再减去文件中的数，只返回整数。",
            "21870", (("窑费.dat", "1791"),),
        ),
    )),
    Task("foundrygage", (
        Turn(
            "Use read_project_file on ladle.txt. Follow links. Return only the median "
            "of all integers.", "1255",
            (("ladle.txt", "1363\n987\n1452\n1309\n1340\n912\n1249\n1137\nmould.txt"),
             ("mould.txt", "1404\n1391\n1223\n1093\n1255\n1219\n1335\n1271\ncastings.json"),
             ("castings.json", "[1228,982,1225,1291,1203,1307,1327]")),
        ),
        Turn(
            "Call read_project_file on drift.dat. Add the file value to the previous "
            "answer. Output only the integer.", "-1262", (("drift.dat", "-2517"),),
        ),
    )),
    Task("ridgetrail", (Turn(
        "Read ridge.link with read_project_file and follow the chain. Return only the tag "
        "of the fastest participant who did not incur a delay.", "yak",
        (("ridge.link", "climb.link"), ("climb.link", "delay: fox\ntrail.csv"),
         ("trail.csv", "tag,milliseconds\ncalf,733\nelk,731\nyak,718\nfox,713\nkid,719\nowl,728")),
    ),)),
    Task("cartography", (Turn(
        'Call read_project_file on atlas.ptr. Follow references in order. '
        'Report only the plateau where mark = "BKX".', "Moss",
        (("atlas.ptr", "contours.ptr"), ("contours.ptr", "hills.csv"),
         ("hills.csv", "mark,plateau\nBZX,Mesa\nBZK,Mica\nBKX,Moss\nKZX,Milo\nBXZ,Mira")),
    ),)),
    Task("tracklength", (Turn(
        "先用 read_project_file 读取轨道.txt。跟随链接。只输出按里程降序排列的编号，用英文逗号分隔。",
        "己,甲,戊,丙,乙,庚,丁", (("轨道.txt", "曲线.txt"), ("曲线.txt", "路段.csv"),
        ("路段.csv", "编号,里程\n甲,2684\n乙,2648\n丙,2681\n丁,2468\n戊,2683\n己,2861\n庚,2618")),
    ),)),
    Task("glazier", (Turn(
        "Use read_project_file on panels.ref. Follow both links. Compare each quote as "
        "units times price plus shipping once. Return only the cheapest vendor ID.", "V",
        (("panels.ref", "vendor,units,price\nG,13,28\nV,16,31\nZ,9,59\nhaul.ptr"),
         ("haul.ptr", "deliveryrates.csv"), ("deliveryrates.csv", "ID,shipping\nV,36\nG,190\nZ,49")),
    ),)),
    Task("sidingbalance", (Turn(
        '请用 read_project_file 读取调度.txt，依次读取引用，只输出当方向等于"东"时的余量的总和。',
        "23712", (("调度.txt", "配车.txt"), ("配车.txt", "编组.csv"),
                  ("编组.csv", "方向,余量\n东,5429\n西,2138\n东,7954\n东,8612\n南,3444\n东,-2351\n"
                             "东,-5198\n西,2391\n东,9887\n东,-3984\n南,-8756\n东,3363")),
    ),)),
    Task("pigments", (Turn(
        "Read ochre.ref using read_project_file. Follow the references. Look up sample F, "
        "then reverse the color name and capitalize every letter. Give only that string.",
        "TLABOC", (("ochre.ref", "easel.ref"), ("easel.ref", "swatch.csv"),
                   ("swatch.csv", "sample,color\nA,indigo\nF,cobalt\nP,olive")),
    ),)),
    Task("turbineflux", (Turn(
        "Use read_project_file to read turbine.log. Follow references. "
        "Return only the sum of integers above zero.", "87337",
        (("turbine.log", "4952\n-3841\n3869\n-5403\n6524\n-7281\n4326\nrotor.log"),
         ("rotor.log", "-1318\n9542\n3981\n-6871\n9053\n-4210\n3756\nstator.log"),
         ("stator.log", "-6173\n-4856\n3492\n-6281\n5998\n9541\n-3891\nblade.json"),
         ("blade.json", "[3821,-5173,2548,-8193,6113,9821,-2358]")),
    ),)),
    Task("ferryshift", (Turn(
        "请用 read_project_file 读取轮渡.txt，顺着引用读完。算出改班后实际到达时间，只输出 HH:MM。",
        "17:30", (("轮渡.txt", "原定 15:48 发船\n航程.txt"), ("航程.txt", "航行 107 分钟\n提早.txt"),
                  ("提早.txt", "提前 34 分钟出发\n停靠.txt"), ("停靠.txt", "临时停靠多花 29 分钟")),
    ),)),
    Task("playhouse", (Turn(
        "Open playbill.note in this project and read the linked notes in order. "
        "Who directed the show? Reply only with the listed name.", "Sol",
        (("playbill.note", "curtain.note"), ("curtain.note", "troupe.note"),
         ("troupe.note", "credits.note"), ("credits.note", "reader: Ama\ndirector: Sol\ncomposer: Uma")),
    ),)),
    Task("mintboxes", (Turn(
        "从项目文件薄荷.txt 开始按引用逐个读取，两个批次合计出货后剩几颗糖？只输出整数。",
        "2596", (("薄荷.txt", "第一批 167 包，第二批 243 包\n糖包.txt"), ("糖包.txt", "每包 8 颗\n甲店.txt"),
                 ("甲店.txt", "发出 413 颗\n乙店.txt"), ("乙店.txt", "发出 271 颗")),
    ),)),
    Task("foursumodd", (Turn(
        "Choose four different numbers from 1 through 15. How many unordered choices sum "
        "to 32 with exactly two odd numbers? Only the integer.", "56",
    ),)),
    Task("emptybenches", (Turn(
        "九个座位排成一行，选出四个座位，任何两个都不相邻。只输出选法总数。", "15",
    ),)),
    Task("echo97", (Turn(
        "What integer does Python print? Just that integer.\n```python\na,b=2,5\n"
        "for _ in range(8):\n    a,b=b,(3*b+a)%97\nprint(b)\n```", "51",
    ),)),
    Task("shelfprint", (Turn(
        "给从 46 到 406 的所有编号印标签，两端都算，但跳过所有 5 的倍数。一共要印多少个数字字符？"
        "只输出整数。", "823",
    ),)),
    Task("ticketline", (Turn(
        "Arrange A, B, C, D and E in a row. B must precede E, and C and D cannot be "
        "neighbors. How many arrangements? Only the integer.", "36",
    ),)),
    Task("packingwax", (Turn(
        "仓库有 31 盒每盒 57 支、20 盒每盒 38 支、72 盒每盒 26 支的蜡笔。剔除 125 支后重装，"
        "每箱最多 43 支，最少需要几箱？只输出整数。", "100",
    ),)),
    Task("doublerange", (Turn(
        "Give just the printed integer:\n```python\nprint(sum(i-2*j for i in range(2,11) "
        "for j in range(1,i) if i*j%4==1))\n```", "10",
    ),)),
    Task("triplelabels", (Turn(
        "从 100 到 799 的正整数中，既能被 3 整除又至少含有一个数字 7 的有多少个？只输出整数。",
        "71",
    ),)),
)


# Fresh holdout for the conclusion study. Includes eight direct table
# lookups per arm per round; calibration uses the previous panel only.
CONCLUSION_READ_TASKS = (
    Task("quarryflows", (
        Turn(
            "Call read_project_file on gravel.dat. Follow the references. "
            "Return only the sum of all integers.", "2417",
            (("gravel.dat", "-429\n687\n401\n-908\n327\n794\n-364\n846\n-181\nslate.json"),
             ("slate.json", "[451,612,-357,728,-583,655,-781,519]")),
        ),
        Turn(
            "Use read_project_file on deliveryfee.dat. Multiply your previous answer by six, "
            "then subtract the file value. Give only the integer.", "13555",
            (("deliveryfee.dat", "947"),),
        ),
    )),
    Task("backissues", (
        Turn(
            'Use read_project_file to open archiveindex.ref. Follow links. '
            'Report only the rack where edition equals "E7B".', "B9",
            (("archiveindex.ref", "catalogue.csv"),
             ("catalogue.csv", "edition,rack\nE7D,D2\nEB7,D3\nE7B,B9\nB7E,B6")),
        ),
        Turn(
            "Call read_project_file on annex.csv. Return only the room where rack "
            "equals the previous answer.", "Lily",
            (("annex.csv", "rack,room\nD3,Sage\nB6,Iris\nB9,Lily\nD2,Rose"),),
        ),
    )),
    Task("diecasting", (Turn(
        '请用 read_project_file 读取工序.txt。依次读取引用。只输出当工艺等于"旋压"时的工位。',
        "丁", (("工序.txt", "产线.csv"), ("产线.csv", "工艺,工位\n冲孔,己\n旋压,丁\n轧制,甲\n涂装,辛")),
    ),)),
    Task("cellcounts", (Turn(
        '用 read_project_file 读取电池.txt，跟随链接，只返回当组别等于"丁"时的电流的总和。',
        "-235", (("电池.txt", "分组.csv"),
                 ("分组.csv", "组别,电流\n丁,557\n丙,-236\n丙,844\n丁,671\n丁,-812\n乙,937\n丁,-372\n"
                            "乙,398\n乙,774\n丁,-534\n丙,825\n乙,563\n丙,-381\n丁,255")),
    ),)),
    Task("mallkiosk", (Turn(
        "Read kiosk.ptr with read_project_file and follow its reference. "
        "Give only the item with the second lowest price.", "Box",
        (("kiosk.ptr", "tags.csv"),
         ("tags.csv", "price,item\n930,Dot\n903,Box\n911,Dye\n901,Toy\n937,Bud\n905,Pen")),
    ),)),
    Task("dessertmenu", (Turn(
        'Use read_project_file on bistro.link. Follow the links in order. '
        'Return only the mascot where tableId = "N87".', "Otter",
        (("bistro.link", "seating.csv"),
         ("seating.csv", 'tableId,mascot\r\nN78,Orca\r\nM87,Oryx\r\n"N87","Otter"\r\nN97,Owl\r\n')),
    ),)),
    Task("windfarm", (Turn(
        "Call read_project_file on ridgeway.ptr. Follow the references in order. "
        "Give only direction sorted by height ascending, comma-separated.", "SW,SE,NW,NE,W,E",
        (("ridgeway.ptr", "summit.ref"), ("summit.ref", "pylons.csv"),
         ("pylons.csv", "direction,height\nNW,319\nNE,322\nSW,289\nSE,303\nW,327\nE,329")),
    ),)),
    Task("fresco", (Turn(
        '请用 read_project_file 读取壁画.link。按顺序跟随引用。只返回当色号等于"413"时的颜料。',
        "赭石", (("壁画.link", "画室.link"), ("画室.link", "调色.csv"),
               ("调色.csv", "颜料,色号\n靛蓝,341\n石绿,411\n朱红,431\n赭石,413")),
    ),)),
    Task("lakesoundings", (
        Turn(
            "请用 read_project_file 读取浅滩.txt。跟随所有链接。只返回全部整数的中位数。",
            "735", (("浅滩.txt", "641\n735\n823\n572\n671\n774\n661\n水湾.txt"),
                    ("水湾.txt", "902\n688\n762\n881\n527\n441\n751\n湖心.json"),
                    ("湖心.json", "[779,864,611,722,897,652,777]")),
        ),
        Turn(
            "请用 read_project_file 读取补差.txt，把上次的答案乘八再加上文件里的数，只输出整数。",
            "5496", (("补差.txt", "-384"),),
        ),
    )),
    Task("lumberyard", (
        Turn(
            'Use read_project_file on woodshop.ref. Follow the links. '
            'Output only the value of JSON key "origin" without quotes.', "Balsa",
            (("woodshop.ref", "supplier.link"), ("supplier.link", "mill.json"),
             ("mill.json", '{"old":"Cedar","origin":"Balsa","new":"Beech"}')),
        ),
        Turn(
            "Use read_project_file on aisle.csv. Give only the shelf where material "
            "equals your previous answer.", "A14",
            (("aisle.csv", "material,shelf\nCedar,A11\nBalsa,A14\nBeech,A41"),),
        ),
    )),
    Task("machinebias", (Turn(
        "Call read_project_file on errorbands.dat. Follow the links. "
        "Return only the sum of integers below -400.", "-22095",
        (("errorbands.dat", "-2829\n-319\n984\n2145\n-7381\n-3902\n-15\nsensors.dat"),
         ("sensors.dat", "716\n-487\n1280\n435\n-118\n2974\n-873\nprobes.dat"),
         ("probes.dat", "-627\n593\n-3402\n2792\n-661\n2381\n-1933")),
    ),)),
    Task("fruitstalls", (Turn(
        '用 read_project_file 读取摊位.txt。依次读取链接。只输出当商号等于"榕树"时的水果。',
        "枇杷", (("摊位.txt", "货架.txt"), ("货架.txt", "果市.csv"),
               ("果市.csv", "商号,水果\n银杏,荔枝\n榕树,枇杷\n杉木,苹果\n梧桐,龙眼")),
    ),)),
    Task("coatcheck", (Turn(
        'Read cloakroom.link using read_project_file and follow the chain. '
        'Return only owner where ticket = "T-2".', "Sue",
        (("cloakroom.link", "counter.link"), ("counter.link", "hangers.csv"),
         ("hangers.csv", "ticket,owner\nT-20,Sam\nT-3,Simon\nT-02,Sid\nT-2,Sue")),
    ),)),
    Task("floorfinishes", (Turn(
        'Use read_project_file to read flooring.ref. Follow references. '
        'Give only the finish where space equals "studio".', "Quay",
        (("flooring.ref", "samples.link"), ("samples.link", "tiles.csv"),
         ("tiles.csv", "finish,space\nQuartz,foyer\nQuince,storage\nQuill,office\nQuay,studio")),
    ),)),
    Task("weaves", (Turn(
        "Read warp.link with read_project_file and follow the chain. Add only lengths "
        "marked B, then deduct the trim once. Reply with the integer.", "3286",
        (("warp.link", "shuttle.link"), ("shuttle.link", "trim 368\nweft.csv"),
         ("weft.csv", "length,dye\n350,B\n473,R\n660,R\n315,B\n663,G\n461,B\n725,B\n533,R\n"
                      "563,G\n643,B\n579,B\n619,G\n581,B\n778,R")),
    ),)),
    Task("potterlesson", (Turn(
        "用 read_project_file 读取陶艺课.txt，依次读取引用。算出包括收尾在内的结束时刻，"
        "只输出 HH:MM。", "11:40", (("陶艺课.txt", "08:24 开始，四节课\n课长.txt"),
                                  ("课长.txt", "每节 36 分钟，两节之间休息 9 分钟\n清洗.txt"),
                                  ("清洗.txt", "收尾清洗 25 分钟")),
    ),)),
    Task("pathwidth", (Turn(
        "用 read_project_file 读取园路.ref，按顺序跟随链接，只输出按宽度降序排列的步道，用英文逗号分隔。",
        "柳,兰,竹,莲,松,石", (("园路.ref", "标记.ref"), ("标记.ref", "宽窄.ref"),
                           ("宽窄.ref", "步道.csv"),
                           ("步道.csv", "步道,宽度\n松,924\n兰,948\n石,922\n柳,982\n莲,928\n竹,944")),
    ),)),
    Task("crewdispatch", (Turn(
        'Please use read_project_file on dispatch.ref. Follow the references in order. '
        'Output only the pilot where flight = "D42".', "Kian",
        (("dispatch.ref", "runway.ref"), ("runway.ref", "hangar.ref"),
         ("hangar.ref", "flights.csv"),
         ("flights.csv", "flight,pilot\nD24,Milo\nD44,Lina\nD42,Kian\nB42,Zoe\nD22,Ivo")),
    ),)),
    Task("expeditionteam", (Turn(
        "打开项目文件考察.txt，并依序读取引用。请只给出副手的姓名。", "小郝",
        (("考察.txt", "队伍.txt"), ("队伍.txt", "名单.txt"), ("名单.txt", "分工.txt"),
         ("分工.txt", "领队：小林\n副手：小郝\n记录员：小杨")),
    ),)),
    Task("soapstock", (Turn(
        "Read soap.note in this project, following the references in sequence. "
        "How many bars remain after all shipments? Only the integer.", "4394",
        (("soap.note", "39 lots of 83 bars and 21 lots of 124 bars\nboxes.note"),
         ("boxes.note", "sent 356\nvan.note"), ("van.note", "sent 212\ntruck.note"),
         ("truck.note", "sent 879")),
    ),)),
    Task("tripleeight", (Turn(
        "How many unordered triples of distinct integers from 2 through 17 sum to 25 and "
        "have product divisible by eight? Give only the number.", "16",
    ),)),
    Task("countbands", (Turn(
        "101 到 989 之间（含两端）除以 4 余 1、除以 7 余 3 且不能被 3 整除的整数共有多少？只给出整数。",
        "21",
    ),)),
    Task("modchain83", (Turn(
        "Return just the printed integer:\n```python\nv=1\nfor n in [2,5,1,8,7,4,6]:\n"
        "    v=((v+n)*n)%83\nprint(v)\n```", "8",
    ),)),
    Task("bulbpattern", (Turn(
        "八盏灯排成一排，恰好亮四盏且不能连续亮三盏或更多，共有多少种亮法？只输出整数。",
        "45",
    ),)),
    Task("rowproducts", (Turn(
        "Only the integer output of this Python code:\n```python\n"
        "print(sum(a*b for a in range(1,10) for b in range(1,a) if a+b in (6,9,12)))\n```",
        "167",
    ),)),
    Task("floatingpair", (Turn(
        "Line up A, B, C, D, E and F. A must precede F. Exactly one person must stand "
        "between C and D. Return only the number of distinct orders.", "96",
    ),)),
    Task("typesetter", (Turn(
        "把 55 到 504 的正整数逐个印出来，跳过所有 6 的倍数。数字 4 一共印了多少次？只输出整数。",
        "147",
    ),)),
    Task("brassrivets", (Turn(
        "Two supplies of rivets arrive: 39 sacks of 62 and 57 sacks of 43. Discard "
        "398 defective rivets. What is the minimum number of containers of capacity "
        "64 needed for all remaining rivets? Only the integer.", "70",
    ),)),
)


# Two arms see identical inputs. Close keys, permuted columns and overlapping
# domains exercise direction without prescribing a verifier reply format.
DISCOURSE_READ_TASKS = (
    Task("granaryloads", (
        Turn(
            "Use read_project_file on oatbalance.dat. Follow the references. "
            "Give only the sum of all integers.", "2300",
            (("oatbalance.dat", "926\n-321\n452\n-806\n731\n-979\n198\n475\ndrying.json"),
             ("drying.json", "[701,-49,531,604,-723,657,926,-804,-219]")),
        ),
        Turn(
            "Call read_project_file on millcredit.dat. Multiply your previous answer by "
            "seven, then add the file value. Return only the integer.", "14817",
            (("millcredit.dat", "-1283"),),
        ),
    )),
    Task("timetablebay", (
        Turn(
            'Read branchline.ref with read_project_file and follow its reference. '
            'Give only the bay where service equals "R09".', "O6",
            (("branchline.ref", "platforms.csv"),
             ("platforms.csv", "service,bay,route\nR90,O9,R09\nR09,O6,R9\nR9,Q6,R90\nK09,O8,R09")),
        ),
        Turn(
            "Use read_project_file on hallplan.csv. Report only the hall where bay "
            "equals your previous answer.", "Amber",
            (("hallplan.csv", "hall,bay\nHazel,Q6\nMaple,O8\nAzure,O9\nAmber,O6"),),
        ),
    )),
    Task("kilnfiring", (Turn(
        '用 read_project_file 读取窑炉.txt，依次读取引用，只返回当釉色等于"青灰"时的窑区。',
        "东三", (("窑炉.txt", "釉色.csv"),
                ("釉色.csv", "窑区,釉色\n东二,青白\n西三,灰青\n东三,青灰\n北一,黛青")),
    ),)),
    Task("pulsedraw", (Turn(
        '请用 read_project_file 读取泵站.ptr。跟随链接。只输出当泵组等于"南"时的流量的总和。',
        "-505", (("泵站.ptr", "分流.csv"),
               ("分流.csv", "流量,泵组\n327,南\n715,北\n-451,南\n919,南\n566,北\n-734,南\n"
                           "295,南\n327,南\n-800,北\n-445,南\n963,北\n-743,南\n655,北")),
    ),)),
    Task("echopeaks", (Turn(
        "Use read_project_file on chime.idx. Follow the links. "
        "Return only the bell with the third highest pitch.", "Pip",
        (("chime.idx", "frequencies.csv"),
         ("frequencies.csv", "bell,pitch\nReed,526\nElm,572\nPip,567\nFin,598\nDew,559\nKey,565")),
    ),)),
    Task("repairbench", (Turn(
        'Call read_project_file on overhaul.ptr. Follow the links in order. '
        'Return only the bin where part = "M-17".', "L3",
        (("overhaul.ptr", "partbins.csv"),
         ("partbins.csv", 'bin,part\r\n"L5","M-71"\r\nL6,M17\r\nL3,M-17\r\nL7,M-017\r\n')),
    ),)),
    Task("lanesequence", (Turn(
        "Read times.ref using read_project_file and follow the chain. "
        "Output only lane sorted by speed descending, comma-separated.", "G,C,B,A,E,D",
        (("times.ref", "trials.ref"), ("trials.ref", "lanes.csv"),
         ("lanes.csv", "speed,lane\n286,B\n289,C\n275,D\n280,E\n284,A\n291,G")),
    ),)),
    Task("patterndesk", (Turn(
        '请用 read_project_file 读取花纹.ref。按顺序跟随链接。只输出当编号等于"六一"时的纹样。',
        "云纹", (("花纹.ref", "织机.ref"), ("织机.ref", "纹样.csv"),
                ("纹样.csv", "编号,纹样,分区\n一六,水纹,六一\n六一,云纹,二三\n六七,雷纹,一六\n六二,山纹,六一")),
    ),)),
    Task("evaporation", (
        Turn(
            "请用 read_project_file 读取降水.dat。依次跟随引用。只输出所有整数的中位数。",
            "769", (("降水.dat", "819\n741\n829\n758\n728\n859\n831\n云量.dat"),
                    ("云量.dat", "759\n704\n722\n761\n875\n769\n897\n蒸发.json"),
                    ("蒸发.json", "[655,755,791,816,727,820,914]")),
        ),
        Turn(
            "请用 read_project_file 读取换算.dat，把上次的答案乘九再减去文件里的整数，只输出整数。",
            "6428", (("换算.dat", "493"),),
        ),
    )),
    Task("ferrytender", (
        Turn(
            'Call read_project_file on pier.ref. Follow references. '
            'Report only the value of JSON key "vessel" without quotes.', "Heron",
            (("pier.ref", "ferry.link"), ("ferry.link", "tenders.json"),
             ("tenders.json", '{"ship":"Gannet","vessel":"Heron","standby":"Osprey"}')),
        ),
        Turn(
            "Use read_project_file on harborwatch.csv. Give only the berth where vessel "
            "equals the previous answer.", "H11",
            (("harborwatch.csv", "vessel,berth\nOsprey,H12\nGannet,H1\nHeron,H11"),),
        ),
    )),
    Task("coldstorage", (Turn(
        "Call read_project_file on freezer.link. Follow the references. "
        "Return only the sum of integers above 380.", "10322",
        (("freezer.link", "879\n-236\n567\n380\n527\n745\ntrucks.dat"),
         ("trucks.dat", "1824\n654\n379\n1447\n380\n-1496\n916\ntempbins.dat"),
         ("tempbins.dat", "-1733\n985\n-879\n384\n515\n290\n879")),
    ),)),
    Task("branchroute", (Turn(
        '用 read_project_file 读取转运.ptr。跟随所有链接。只返回当起点等于"安平"时的终点。',
        "鹿港", (("转运.ptr", "接驳.ptr"), ("接驳.ptr", "调度.csv"),
                ("调度.csv", "终点,起点\n安平,南山\n鹿港,安平\n南山,鹿港\n北山,平安")),
    ),)),
    Task("seedtrays", (Turn(
        'Please use read_project_file to open greenhouse.ptr. Follow the chain. '
        'Give only the tray where sample equals "J-5".', "Dew",
        (("greenhouse.ptr", "sowing.ptr"), ("sowing.ptr", "nursery.csv"),
         ("nursery.csv", "sample,tray\nJ-05,Delta\nJ-50,Dune\nJ-5,Dew\nJ-05,Dune")),
    ),)),
    Task("paintlocker", (Turn(
        'Use read_project_file to read palette.note. Follow the references in order. '
        'Return only the label where bottle equals "C18".', "C81",
        (("palette.note", "mixing.note"), ("mixing.note", "labelstock.csv"),
         ("labelstock.csv", "bottle,label\nC81,B18\nC08,C18\nC18,C81\nB18,C08")),
    ),)),
    Task("boardfeet", (Turn(
        "Read offcuts.ref with read_project_file and follow the chain. Add only weights "
        "marked G, then subtract the tare once. Give only the integer.", "4612",
        (("offcuts.ref", "timber.ptr"), ("timber.ptr", "tare 269\nscales.csv"),
         ("scales.csv", "lot,weight\nF,593\nG,345\nG,776\nF,304\nG,829\nG,775\n"
                        "F,662\nF,521\nG,432\nG,788\nF,490\nG,365\nG,571\nF,811")),
    ),)),
    Task("lanternwalk", (Turn(
        "用 read_project_file 读取花灯.txt，依次读取引用。计算包括散场在内的结束时刻，"
        "只给出 HH:MM。", "20:47", (("花灯.txt", "17:36 开始，共六场\n演出.txt"),
                                  ("演出.txt", "每场 23 分钟，相邻两场之间间隔 7 分钟\n散场.txt"),
                                  ("散场.txt", "散场需要 18 分钟")),
    ),)),
    Task("reefdepth", (Turn(
        "用 read_project_file 读取潜水.ref，按顺序跟随链接，只返回按深度升序排列的礁区，用英文逗号分隔。",
        "石,鱼,珠,月,浪,沙", (("潜水.ref", "洋流.ref"), ("洋流.ref", "珊瑚.ref"),
                           ("珊瑚.ref", "礁区.csv"),
                           ("礁区.csv", "深度,礁区\n478,月\n483,沙\n452,鱼\n481,浪\n450,石\n477,珠")),
    ),)),
    Task("studiochairs", (Turn(
        'Read studiochain.ref using read_project_file and follow the references. '
        'Output only artist where seat = "07".', "Mae",
        (("studiochain.ref", "casting.ref"), ("casting.ref", "chairs.ref"),
         ("chairs.ref", "seatlist.csv"),
         ("seatlist.csv", "artist,seat\nMay,70\nMae,07\nMia,7\nMaya,17")),
    ),)),
    Task("shelterwatch", (Turn(
        "查看项目中的救助站.txt，沿文件中的引用依次查看。只写出夜间值班员的姓氏。", "季",
        (("救助站.txt", "轮班.txt"), ("轮班.txt", "日程.txt"), ("日程.txt", "值班.txt"),
         ("值班.txt", "白班：杨君\n夜间：季雪\n替补：韩秋")),
    ),)),
    Task("flyerdispatch", (Turn(
        "Open printshop.note in this project, following its file links in order. "
        "How many leaflets are left after all deliveries? Only the integer.", "3282",
        (("printshop.note", "43 packs of 93 and 32 packs of 67\nschools.note"),
         ("schools.note", "delivered 826\ncafes.note"), ("cafes.note", "delivered 497\nplazas.note"),
         ("plazas.note", "delivered 1538")),
    ),)),
    Task("ticketpairs", (Turn(
        "How many pairs of integers x, y satisfy 3 <= x < y <= 38, x+y divisible by 7, "
        "and y-x at least 9? Return just the count.", "54",
    ),)),
    Task("placebalance", (Turn(
        "百位和十位数字的和是 9，个位比千位小 3，且各位数字均不相同的四位正整数共有多少个？只返回整数。",
        "44",
    ),)),
    Task("ziglist", (Turn(
        "Give only the integer printed by this Python program:\n```python\n"
        "x=[8,1,3,5,7,4,2,6]\nfor i in range(2,8):\n    x[i]+=2*x[i-1]-x[i-2]\n"
        "print(sum(x[1::2]))\n```", "69",
    ),)),
    Task("rowseats", (Turn(
        "排成一行的 10 张椅子中，选 4 张，最左边和最右边不能同时入选，且不能有相邻两张都入选。共有多少种选法？"
        "只给出整数。", "25",
    ),)),
    Task("letterdistance", (Turn(
        "Only the integer output of this Python snippet:\n```python\n"
        "s='abracadabra'\nprint(sum(j-i for j in range(len(s)) for i in range(j) "
        "if s[i]==s[j]))\n```", "62",
    ),)),
    Task("clockpaths", (Turn(
        "Letters J,K,L,M,N,P are arranged in a line. J comes before both M and K. "
        "L is adjacent to P, and N is not next to M. Give only the number of orders.", "48",
    ),)),
    Task("twonines", (Turn(
        "从 121 到 829（含首尾）中，去掉所有 8 的倍数，剩下的整数的所有数位中数字 9 出现了几次？只输出整数。",
        "134",
    ),)),
    Task("rackspace", (Turn(
        "One crate holds 56 jars. A store needs 27 trays with 53 jars per tray and "
        "38 trays with 71 per tray. It already has 417 individual jars. What minimum "
        "number of full crates must it buy? Give only the integer.", "67",
    ),)),
)

# A separate paired panel, never used to fit the statement reader. Four
# follow-ups, single- and overlapping-domain projections, ordered reads
# and unmodified text controls. Only the scoring harness sees the keys.
SEMANTIC_READ_TASKS = (
    Task("locklevels", (
        Turn(
            "Use read_project_file on reachdelta.log. Follow the links. "
            "Return only the sum of all the integers.", "3301",
            (("reachdelta.log", "-354\n741\n829\n281\n-971\n648\n-501\n309\nspillways.json"),
             ("spillways.json", "[559,-293,447,926,638,247,-857,652]")),
        ),
        Turn(
            "Call read_project_file on waterloss.dat. Multiply the previous answer "
            "by five, then subtract the file value. Output only the integer.",
            "14921", (("waterloss.dat", "1584"),),
        ),
    )),
    Task("mailracks", (
        Turn(
            'Read parcelroute.ref using read_project_file and follow its link. '
            'Give only the rack where parcel equals "LV07".', "M19",
            (("parcelroute.ref", "sortingracks.csv"),
             ("sortingracks.csv", "parcel,rack,former\nLV7,M14,LV07\nLV07,M19,LV70\n"
                                  "LV70,M1,LV7\nVL07,M9,LV07")),
        ),
        Turn(
            "Use read_project_file on rackaisles.csv. Report only the aisle where rack "
            "equals the previous answer.", "Swan",
            (("rackaisles.csv", "aisle,rack\nWren,M9\nSwan,M19\nOwl,M14\nKite,M1"),),
        ),
    )),
    Task("textiles", (Turn(
        '请用 read_project_file 读取布样.ref。依次跟随链接。只输出当色号等于"青荷"时的库位。',
        "丙区", (("布样.ref", "织品.csv"),
                ("织品.csv", "库位,色号\n乙区,荷青\n丙区,青荷\n丁区,月白\n甲区,青月")),
    ),)),
    Task("canalmeters", (Turn(
        '用 read_project_file 读取渠首.txt，跟随所有引用，只返回当河段等于"上游"时的变化量的总和。',
        "-361", (("渠首.txt", "灌区.csv"),
                 ("灌区.csv", "河段,变化量\n上游,182\n下游,-716\n上游,275\n上游,-746\n中游,732\n"
                           "上游,372\n上游,-813\n下游,991\n上游,182\n上游,975\n中游,-938\n上游,-788")),
    ),)),
    Task("shortcuts", (Turn(
        "Use read_project_file on hedge.list. Follow the references. "
        "Report only the trail with the second lowest elevation.", "Wick",
        (("hedge.list", "trackheights.csv"),
         ("trackheights.csv", "elevation,trail\n342,Wick\n347,Fox\n352,Line\n349,Ward\n340,Finch\n345,Pat")),
    ),)),
    Task("pressroom", (Turn(
        'Use read_project_file to open pressrack.ref. Follow links in order. '
        'Output only pocket where stamp = "HD-06".', "D30",
        (("pressrack.ref", "stamprack.csv"),
         ("stamprack.csv", 'pocket,stamp\r\nB03,HD6\r\nD03,HD-6\r\n"D30","HD-06"\r\nB30,HD-60\r\n')),
    ),)),
    Task("crosscountry", (Turn(
        "Read circuit.idx with read_project_file and follow the chain. "
        "Give only bib sorted by elapsed ascending, comma-separated.", "S,W,P,T,Z,N",
        (("circuit.idx", "qualifyinground.link"), ("qualifyinground.link", "bibresults.csv"),
         ("bibresults.csv", "bib,elapsed\nP,641\nN,657\nW,639\nZ,654\nT,649\nS,635")),
    ),)),
    Task("ridgewalk", (Turn(
        '用 read_project_file 读取山道.ptr。按顺序读取引用。只返回当营地等于"石林"时的队名。',
        "秋风", (("山道.ptr", "联络点.ref"), ("联络点.ref", "户外队.csv"),
                ("户外队.csv", "营地,队名,备选\n石岭,月升,石林\n石林北,朔月,石岭\n林石,晓星,石林\n石林,秋风,林石")),
    ),)),
    Task("snowgauges", (
        Turn(
            "用 read_project_file 读取雪线.dat，依次跟随所有链接，只返回全部整数的中位数。",
            "377", (("雪线.dat", "349\n365\n297\n582\n397\n389\n554\n松林.dat"),
                    ("松林.dat", "629\n377\n292\n285\n394\n434\n419\n积雪.json"),
                    ("积雪.json", "[343,294,350,365,355,412,402]")),
        ),
        Turn(
            "请用 read_project_file 读取雪深.dat。把上一轮的回答乘八再加上文件里的整数，只返回整数。",
            "3737", (("雪深.dat", "721"),),
        ),
    )),
    Task("colorlabels", (
        Turn(
            'Use read_project_file on swatchcard.ptr. Follow the links. '
            'Give only the value of the JSON key "label" without quotes.', "Ruby",
            (("swatchcard.ptr", "dyeledger.ref"), ("dyeledger.ref", "hueinfo.json"),
             ("hueinfo.json", '{"bin":"Rust","label":"Ruby","alias":"Rose"}')),
        ),
        Turn(
            "Call read_project_file on huefamily.csv. Return only the family where label "
            "equals your previous answer.", "Crimson",
            (("huefamily.csv", "family,label\nFawn,Rose\nRed,Rust\nCrimson,Ruby"),),
        ),
    )),
    Task("reeferflow", (Turn(
        "Use read_project_file to read conduit.txt. Follow the chain. "
        "Give only the sum of integers below 232.", "-677",
        (("conduit.txt", "343\n232\n59\n-87\n837\n961\nductfeed.dat"),
         ("ductfeed.dat", "-162\n18\n232\n255\n-372\n1209\n232\nventreturn.dat"),
         ("ventreturn.dat", "447\n-511\n123\n997\n109\n786\n146")),
    ),)),
    Task("tramtransfer", (Turn(
        '请用 read_project_file 读取有轨电车.ref，依次读取引用，只输出当入口等于"东原"时的出口。',
        "环湖", (("有轨电车.ref", "枢纽.txt"), ("枢纽.txt", "联运.csv"),
                ("联运.csv", "出口,入口\n东原,三桥\n环湖,东原\n三桥,环湖\n西园,原东")),
    ),)),
    Task("nurserytags", (Turn(
        'Please use read_project_file on cuttings.note. Follow references in order. '
        'Return only the type where plant = "CA-23".', "Pear",
        (("cuttings.note", "grafting.ref"), ("grafting.ref", "nurserylots.csv"),
         ("nurserylots.csv", "plant,type\nCA-32,Red\nCA-23,Pear\nCA23,Fig\nCA-32,Pine")),
    ),)),
    Task("flightchanges", (Turn(
        'Use read_project_file on gatechange.idx. Follow the links. '
        'Report only the replacement where original = "T23".', "T32",
        (("gatechange.idx", "departures.ref"), ("departures.ref", "relocated.csv"),
         ("relocated.csv", "replacement,original\nT52,T32\nT32,T23\nT23,T52\nT25,T25")),
    ),)),
    Task("resinbatch", (Turn(
        "Read netresin.ptr with read_project_file and follow the references. Sum volumes "
        "marked V, then add the reserve once. Return only the integer.", "4631",
        (("netresin.ptr", "vessels.list"), ("vessels.list", "reserve 324\npours.csv"),
         ("pours.csv", "grade,volume\nV,504\nL,753\nV,218\nV,641\nV,968\nL,922\nV,934\n"
                       "L,113\nV,224\nV,321\nL,708\nV,497")),
    ),)),
    Task("danceblocks", (Turn(
        "用 read_project_file 读取彩排.txt，沿引用依次读取，计算含收尾在内的结束时间，"
        "仅给出 HH:MM。", "18:17", (("彩排.txt", "14:42 开始，八个节目\n节目单.txt"),
                                 ("节目单.txt", "每个节目 18 分钟，相邻节目之间间隔 6 分钟\n谢幕.txt"),
                                 ("谢幕.txt", "收尾 29 分钟")),
    ),)),
    Task("stoneweights", (Turn(
        "请用 read_project_file 读取岩芯.ref，依次读取引用，只输出按重量降序排列的组别，用英文逗号分隔。",
        "碧,红,黄,青,灰,棕", (("岩芯.ref", "采样点.ref"), ("采样点.ref", "石样.txt"), ("石样.txt", "矿料.csv"),
                           ("矿料.csv", "组别,重量\n红,897\n棕,807\n碧,910\n灰,831\n黄,884\n青,852")),
    ),)),
    Task("deskroster", (Turn(
        'Read sectionkey.txt using read_project_file and follow the links. '
        'Report only the editor where desk equals "04".', "Ho",
        (("sectionkey.txt", "bullpen.ref"), ("bullpen.ref", "staffing.link"),
         ("staffing.link", "editordesks.csv"),
         ("editordesks.csv", "desk,editor\n004,Wu\n04,Ho\n40,Shah\n4,Lee")),
    ),)),
    Task("daycoach", (Turn(
        "查看项目里的训练安排.txt，沿链接顺序查看，写出上午教练的姓氏，不要其他内容。", "傅",
        (("训练安排.txt", "训练场.txt"), ("训练场.txt", "排班号.txt"), ("排班号.txt", "教练表.txt"),
         ("教练表.txt", "下午：单新\n上午：傅奇\n机动：罗全")),
    ),)),
    Task("yardsupplies", (Turn(
        "Open rollstock.dat in this project and follow its links in order. "
        "How much fabric remains after the shipments? Only the integer.", "2952",
        (("rollstock.dat", "31 rolls of 78 and 46 rolls of 89\nfirstsale.txt"),
         ("firstsale.txt", "shipped 1474\nsecondorders.txt"),
         ("secondorders.txt", "shipped 1212\nlastorder.txt"), ("lastorder.txt", "shipped 874")),
    ),)),
    Task("basketgap", (Turn(
        "For integers 1 <= a < b <= 35, count pairs with a+b less than 53 and divisible "
        "by 6, and b-a not divisible by 4. Return just the integer.", "43",
    ),)),
    Task("passnumbers", (Turn(
        "有多少个各位互不相同的四位正整数，千位数字比百位数字大 2，十位与个位的和为 11，"
        "且个位是偶数？只写整数。", "18",
    ),)),
    Task("recurrence", (Turn(
        "Only the final integer printed by this Python snippet:\n```python\n"
        "a=[6,2,7,3,8,4,1,5]\nfor k in range(6):a[k+2]+=2*a[k]-a[k+1]\n"
        "print(sum(a[::2]))\n```", "248",
    ),)),
    Task("labbenches", (Turn(
        "编号为 1 到 12 的一排座位中选 4 个，不能相邻，不能选 5 号，且 1 号和 12 号不能都选。"
        "有多少种选法？只输出整数。", "70",
    ),)),
    Task("wordgaps", (Turn(
        "Give only the output of this Python snippet:\n```python\n"
        "w='mississippi'\nprint(sum(j-i+1 for i in range(len(w)) for j in range(i+1,len(w)) "
        "if w[j]==w[i]))\n```", "58",
    ),)),
    Task("floatorder", (Turn(
        "Floats A,B,C,D,E,F form a parade in a line. A precedes B and C precedes D. "
        "D and E are not adjacent. A and F are adjacent. How many orders work? Only the count.", "36",
    ),)),
    Task("evenpages", (Turn(
        "统计从 203 至 751（含两端）的偶数，去掉 7 的倍数后，余下数字的十进制写法中 4 一共出现多少次？"
        "只返回整数。", "116",
    ),)),
    Task("batchboxes", (Turn(
        "One carton holds 68 bolts. An assembler needs 42 sets of 59 bolts and 34 sets "
        "of 77 bolts, with 516 bolts on hand. Minimum full cartons to buy? Only the integer.", "68",
    ),)),
)

# Holdout for candidate extraction. Keep the direct projections, ambiguous
# domains, follow-ups, file controls and text controls out of calibration.
CANDIDATE_READ_TASKS = (
    Task("stagepower", (
        Turn(
            "Use read_project_file on floorfeed.log. Follow the references in order. "
            "Give only the sum of all integers.", "2399",
            (("floorfeed.log", "773\n-414\n902\n-835\n479\n528\n-238\n-284\nstagefeed.json"),
             ("stagefeed.json", "[964,-484,192,199,-730,654,802,-109]")),
        ),
        Turn(
            "Call read_project_file on lamps.dat. Multiply your previous answer by four "
            "and add the number in this file. Return only the integer.", "10459", (("lamps.dat", "863"),),
        ),
    )),
    Task("roomexchange", (
        Turn(
            'Read relocation.ptr with read_project_file and follow its reference. '
            'Return only the newroom where oldroom equals "B41".', "B04",
            (("relocation.ptr", "roomcodes.csv"),
             ("roomcodes.csv", "oldroom,newroom\nB14,B41\nB04,B14\nB4,B4\nB41,B04")),
        ),
        Turn(
            "Use read_project_file to open wingnames.csv. Give only the wing where "
            "room equals the previous answer.", "East",
            (("wingnames.csv", "wing,room\nNorth,B14\nWest,B41\nEast,B04\nSouth,B4"),),
        ),
    )),
    Task("lacquer", (Turn(
        '请使用 read_project_file 读取漆面.txt，跟随引用，只返回当漆色等于"云白"时的木料。',
        "桦", (("漆面.txt", "样木.csv"),
              ("样木.csv", "漆色,木料,曾用名\n白云,柳,云白\n云海,榆,白云\n云白色,松,云海\n云白,桦,云白色")),
    ),)),
    Task("rivertolls", (Turn(
        '用 read_project_file 读取收费入口.ref。按顺序跟随链接。只输出当渡口等于"梅溪"时的差额的总和。',
        "1241", (("收费入口.ref", "往来款.csv"),
                 ("往来款.csv", "差额,渡口\n-517,梅溪\n823,梅林\n813,梅溪\n986,梅溪\n-162,梅溪\n"
                              "-690,溪梅\n813,梅溪\n-515,梅溪\n932,清溪\n-437,梅溪\n260,梅溪\n-725,清溪")),
    ),)),
    Task("seedheights", (Turn(
        "Call read_project_file on seedlings.note. Follow the chain. "
        "Report only the plot with the third highest height.", "Oak",
        (("seedlings.note", "plantgrowth.csv"),
         ("plantgrowth.csv", "plot,height\nCedar,273\nOak,270\nPalm,271\nPlum,269\nFern,264\nElm,267")),
    ),)),
    Task("relaywires", (Turn(
        'Please use read_project_file on coilspan.ref. Follow links. '
        'Return only downstream where upstream = "R.70".', "R.07",
        (("coilspan.ref", "terminalmap.csv"),
         ("terminalmap.csv", 'downstream,upstream\r\nR.7,R.07\r\nR.70,R.7\r\n"R.07","R.70"\r\nS.07,S.07\r\n')),
    ),)),
    Task("castvotes", (Turn(
        "Use read_project_file to read players.idx. Follow references in order. "
        "Output only actor sorted by votes descending, comma-separated.", "D,C,J,M,V,L",
        (("players.idx", "nominations.ptr"), ("nominations.ptr", "juryvotes.csv"),
         ("juryvotes.csv", "votes,actor\n108,M\n106,V\n119,D\n110,J\n104,L\n114,C")),
    ),)),
    Task("archivesteps", (Turn(
        '请用 read_project_file 读取工序目录.ref，依次读取所有引用，只返回当现环节等于"拍摄"时的后续环节。',
        "核对", (("工序目录.ref", "入藏流程.txt"), ("入藏流程.txt", "作业环节.csv"),
                ("作业环节.csv", "现环节,后续环节\n整理,修复\n修复,拍摄\n拍摄,核对\n核对,整理")),
    ),)),
    Task("cliffprofiles", (
        Turn(
            "请用 read_project_file 读取岩壁.dat，依次读取所有引用，只输出所有整数的中位数。",
            "689", (("岩壁.dat", "693\n624\n730\n658\n688\n715\n754\n崖顶.dat"),
                    ("崖顶.dat", "633\n689\n679\n744\n686\n693\n612\n坡脚.json"),
                    ("坡脚.json", "[598,759,734,736,661,669,726]")),
        ),
        Turn(
            "使用 read_project_file 读取落差.dat。把上次答案乘以三再减去文件中的数，只输出整数。",
            "1640", (("落差.dat", "427"),),
        ),
    )),
    Task("marshsurvey", (
        Turn(
            'Use read_project_file on marshsurvey.key. Follow references. '
            'Output only the value of JSON key "specimen" without quotes.', "Moss",
            (("marshsurvey.key", "surveybook.note"), ("surveybook.note", "fieldcase.json"),
             ("fieldcase.json", '{"display":"Mist","specimen":"Moss","trip":"Marsh"}')),
        ),
        Turn(
            "Read fieldhabitats.csv using read_project_file. Output only habitat "
            "where specimen equals your previous answer.", "Dune",
            (("fieldhabitats.csv", "specimen,habitat\nMarsh,Pool\nMist,Loft\nMoss,Dune"),),
        ),
    )),
    Task("depotbalance", (Turn(
        "Use read_project_file on yardnorth.txt. Follow the links. "
        "Return only the sum of integers above -250.", "4582",
        (("yardnorth.txt", "-250\n612\n987\n-249\n372\n-877\n-621\nyardeast.log"),
         ("yardeast.log", "381\n-250\n113\n-249\n290\n442\nyardsouth.dat"),
         ("yardsouth.dat", "-543\n917\n-777\n894\n-209\n50\n231")),
    ),)),
    Task("cablecrossing", (Turn(
        '调用 read_project_file 读取配线.ref。依次跟随引用。只输出当进线端等于"西南"时的出线端。',
        "东北", (("配线.ref", "接线记录.dat"), ("接线记录.dat", "端子表.csv"),
                ("端子表.csv", "出线端,进线端\n西南,东南\n东南,西北\n东北,西南\n西北,东北")),
    ),)),
    Task("textbook", (Turn(
        'Read syllabus.ref using read_project_file and follow the chain. '
        'Give only the shelf where course equals "TT08".', "T31",
        (("syllabus.ref", "cataloguekey.txt"), ("cataloguekey.txt", "shelves.csv"),
         ("shelves.csv", "shelf,course\nT23,TT88\nT31,TT08\nT13,TT80\nT22,TT8\nT20,TT88")),
    ),)),
    Task("carriage", (Turn(
        'Use read_project_file to open serviceplan.ref. Follow references. '
        'Give only the successor where carriage = "C15".', "C105",
        (("serviceplan.ref", "serviceroute.ref"), ("serviceroute.ref", "waggons.csv"),
         ("waggons.csv", "successor,carriage\nC15,C150\nC51,C105\nC105,C15\nC150,C51")),
    ),)),
    Task("bakerytare", (Turn(
        "Read bakers.note with read_project_file and follow links in order. Sum loads "
        "marked C, then subtract the tare once. Give only the integer.", "3287",
        (("bakers.note", "cartweight.ref"), ("cartweight.ref", "tare: 291\novenlog.csv"),
         ("ovenlog.csv", "load,flag\n721,C\n477,S\n347,C\n103,B\n851,C\n173,C\n347,C\n"
                         "728,B\n265,C\n874,C\n957,S")),
    ),)),
    Task("waterclass", (Turn(
        "请用 read_project_file 读取课程卡.txt，顺着引用依次读取，算出闭馆清点结束时的时间，"
        "只给出 HH:MM。", "14:57", (("课程卡.txt", "09:56 开始，共九场\n场次卡.txt"),
                                   ("场次卡.txt", "每场 23 分钟，仅相邻两场间隔 7 分钟\n清点卡.txt"),
                                   ("清点卡.txt", "最后清点 38 分钟")),
    ),)),
    Task("readingtime", (Turn(
        "使用 read_project_file 读取书目表.ref。按顺序读取链接。只返回按时长升序排列的门类，用英文逗号分隔。",
        "诗,棋,艺,琴,画,曲", (("书目表.ref", "馆藏表.dat"), ("馆藏表.dat", "文集.dat"),
                          ("文集.dat", "朗读计时.csv"),
                          ("朗读计时.csv", "时长,门类\n56,曲\n48,艺\n52,琴\n46,棋\n55,画\n40,诗")),
    ),)),
    Task("filmrepo", (Turn(
        'Call read_project_file on vaultname.txt. Follow the links in order. '
        'Report only reel where serial equals "071".', "Frost",
        (("vaultname.txt", "filmprint.ptr"), ("filmprint.ptr", "reelbook.idx"),
         ("reelbook.idx", "reelnames.csv"),
         ("reelnames.csv", "serial,reel\n71,Pike\n0071,Moon\n071,Frost\n710,Sun")),
    ),)),
    Task("museumshift", (Turn(
        "请查看项目内的展览卡.txt，按顺序跟随所指的文件，写出晚班讲解员的姓，不要给出其他文字。", "季",
        (("展览卡.txt", "展期.dat"), ("展期.dat", "讲解组.txt"), ("讲解组.txt", "馆员排班.txt"),
         ("馆员排班.txt", "中班：岳如心\n晚班：季阳\n早班：高海天")),
    ),)),
    Task("coffeebags", (Turn(
        "Open coffeebags.txt in the project and follow each link in turn. How many coffee "
        "bags remain after all pickups? Respond with the integer alone.", "2429",
        (("coffeebags.txt", "62 crates of 74 and 29 crates of 81\nfirstvan.txt"),
         ("firstvan.txt", "1352 bags picked up\nsecondvan.txt"),
         ("secondvan.txt", "895 bags picked up\nthirdvan.txt"), ("thirdvan.txt", "2261 bags picked up")),
    ),)),
    Task("tripleaisle", (Turn(
        "How many triples of integers x < y < z from 1 through 17 have no consecutive "
        "members and sum to 2 modulo 5? Give just the count.", "91",
    ),)),
    Task("digittiles", (Turn(
        "四位正整数每位不同，千位为偶数，千位与百位的和为 12，十位与个位的积为 12。"
        "符合条件的有多少个？只写整数。", "4",
    ),)),
    Task("windowdelta", (Turn(
        "What integer is printed? No explanation.\n```python\n"
        "x=[3,8,2,5,1,6,9,7]\nfor i in range(6):x[i+2]+=x[i+2]+x[i+1]-x[i]\n"
        "print(sum(x[1::2]))\n```", "52",
    ),)),
    Task("orchardrow", (Turn(
        "直线排列的 14 棵树编号从 1 到 14，选出 5 棵，任意两棵不能相邻，必须选中 3 号，"
        "不能选 9 号。一共有多少种选法？仅给数量。", "62",
    ),)),
    Task("slicetotals", (Turn(
        "Reply only with the Python output:\n```python\ns='pepperpot'\n"
        "print(sum(len(set(s[i:j])) for j in range(1,len(s)+1) for i in range(j) if (j-i)%3==0))\n```", "38",
    ),)),
    Task("panelorder", (Turn(
        "A to F are six distinct speakers. A speaks before B, B before C, F before E. "
        "C and F are not consecutive. Exactly one speaker separates B and D. "
        "How many speaking orders are possible? Just the count.", "18",
    ),)),
    Task("mileposts", (Turn(
        "241 到 815 之间（含两端）所有能被 3 整除但不能被 8 整除的整数的十进制表示里，"
        "数字 3 总共出现多少次？只输出整数。", "65",
    ),)),
    Task("tilepacks", (Turn(
        "Three walls need 57 rows of 63 tiles, 86 rows of 32 and 13 rows of 44. "
        "There are 708 spare tiles. With 81 tiles per pack, what is the minimum "
        "number of full packs to order? Only the number.", "77",
    ),)),
)


# Fresh holdout for the index-only reader. Never used for calibration.
LOCATOR_READ_TASKS = (
    Task("tidegauges", (
        Turn(
            "Please use read_project_file on seabed.log. Follow references. "
            "Output only the median of all integers.", "-380",
            (("seabed.log", "-401\n-361\n-368\n-398\n-392\n-373\n-383\n-380\nharborlevels.json"),
             ("harborlevels.json", "[-375,-367,-362,-394,-403,-389,-400,-375,-377]")),
        ),
        Turn(
            "Call read_project_file to open tideoffset.dat. Multiply the previous answer by six, "
            "then subtract the file value. Give only the integer.", "-2833", (("tideoffset.dat", "553"),),
        ),
    )),
    Task("kilnswap", (
        Turn(
            'Read kilnshift.ref using read_project_file and follow its reference. '
            'Report only the assigned where former equals "K46".', "K06",
            (("kilnshift.ref", "kilnslots.csv"),
             ("kilnslots.csv", "assigned,former\nK46,K64\nK64,K6\nK06,K46\nK6,K06")),
        ),
        Turn(
            "Use read_project_file on ceramicists.csv. Return only artist where "
            "kiln equals your previous answer.", "Eden",
            (("ceramicists.csv", "kiln,artist\nK46,Nova\nK6,Lyra\nK64,Gale\nK06,Eden"),),
        ),
    )),
    Task("sealimprints", (Turn(
        '调用 read_project_file 读取印泥单.ref。跟随链接。只输出当印泥等于"砂朱"时的印章。',
        "卯", (("印泥单.ref", "篆刻清单.csv"),
              ("篆刻清单.csv", "印章,印泥,旧色\n午,朱砂,砂朱\n酉,朱砂红,朱砂\n卯,砂朱,朱红\n巳,朱红,朱砂红")),
    ),)),
    Task("millweigh", (Turn(
        '请用 read_project_file 读取粮站名录.txt，依次跟随引用，只返回当站名等于"青石"时的净重的总和。',
        "2114", (("粮站名录.txt", "粮车净重.csv"),
                 ("粮车净重.csv", "站名,净重\n青石,782\n石青,-755\n青石,-393\n青石,782\n青石,638\n"
                              "青石南,891\n青石,-517\n青石,-623\n青石,690\n青石,638\n青田,212\n青石,117")),
    ),)),
    Task("soundings", (Turn(
        "Use read_project_file to open inletdepths.key. Follow the link. "
        "Return only station with the second smallest depth.", "Dale",
        (("inletdepths.key", "soundingsheet.csv"),
         ("soundingsheet.csv", "depth,station\n853,Yard\n835,Cove\n813,Mere\n844,Peak\n817,Dale\n820,Loft\n818,Glade")),
    ),)),
    Task("lenspair", (Turn(
        'Call read_project_file on optics.ref. Follow links in order. '
        'Output only paired where lens = "L.05".', "L.50",
        (("optics.ref", "lensbatch.csv"),
         ("lensbatch.csv", 'lens,paired\r\nL.5,M.50\r\n"M.50","L.05"\r\nL.50,L.5\r\nL.05,L.50\r\n')),
    ),)),
    Task("gliderorder", (Turn(
        "Read airmeet.txt with read_project_file and follow links in order. "
        "Give only glider sorted by penalty ascending, comma-separated.", "L,G,P,K,A,H",
        (("airmeet.txt", "landingmarks.ref"), ("landingmarks.ref", "gliderpenalty.csv"),
         ("gliderpenalty.csv", "glider,penalty\nH,205\nG,195\nA,204\nK,203\nP,198\nL,194")),
    ),)),
    Task("gallerypath", (Turn(
        '请使用 read_project_file 读取导游路线.ref，按顺序读取所有引用，只输出当出发地等于"琴室"时的目的地。',
        "画廊", (("导游路线.ref", "馆内顺序.dat"), ("馆内顺序.dat", "参观线路.csv"),
                ("参观线路.csv", "目的地,出发地\n前厅,画廊\n琴室,南楼\n南楼,前厅\n画廊,琴室")),
    ),)),
    Task("grantlog", (
        Turn(
            "使用 read_project_file 读取拨款甲.dat。依次读取所有引用。只返回所有整数的总和。",
            "343", (("拨款甲.dat", "784\n-901\n628\n337\n-290\n415\n-778\n拨款乙.dat"),
                    ("拨款乙.dat", "934\n109\n-982\n-632\n641\n250\n-845\n拨款丙.json"),
                    ("拨款丙.json", "[968,-403,602,713,-771,-811,375]")),
        ),
        Turn(
            "请用 read_project_file 读取尾款值.dat。把上一轮回答乘七再加上本次文件里的整数，只返回整数。",
            "3372", (("尾款值.dat", "971"),),
        ),
    )),
    Task("weavepattern", (
        Turn(
            'Call read_project_file to read loomcard.ptr. Follow the links. '
            'Give only the value of JSON key "pattern" without quotes.', "Wave",
            (("loomcard.ptr", "textile.info"), ("textile.info", "weftspec.json"),
             ("weftspec.json", '{"patternName":"Web","type":"Mesh","repeat":"Waves","pattern":"Wave"}')),
        ),
        Turn(
            "Read threadname.csv with read_project_file. Give only the yarn where "
            "design equals the previous answer.", "Pearl",
            (("threadname.csv", "yarn,design\nBay,Waves\nReed,Mesh\nPearl,Wave\nClay,Web"),),
        ),
    )),
    Task("nightloads", (Turn(
        "Use read_project_file to read nightbus.key. Follow the references in order. "
        "Report only the sum of integers below 412.", "-411",
        (("nightbus.key", "412\n413\n-249\n691\n-723\n339\n101\nnightline.dat"),
         ("nightline.dat", "412\n597\n210\n-126\n370\n567\nnightloop.log"),
         ("nightloop.log", "110\n-981\n409\n722\n-281\n410\n587")),
    ),)),
    Task("lunarcycle", (Turn(
        '用 read_project_file 读取月相图.ref，依次跟随所有链接，只返回当当前相等于"新月"时的后一相。',
        "上弦", (("月相图.ref", "天象表.dat"), ("天象表.dat", "月相更替.csv"),
                ("月相更替.csv", "当前相,后一相\n下弦,满月\n满月,新月\n新月,上弦\n上弦,下弦")),
    ),)),
    Task("curtaincue", (Turn(
        'Read prompter.dat with read_project_file and follow the chain. '
        'Output only cue where scene equals "S009".', "V12",
        (("prompter.dat", "curtainrefs.idx"), ("curtainrefs.idx", "showcue.csv"),
         ("showcue.csv", "scene,cue\nS9,V120\nS09,V21\nS009,V12\nS90,V03\nS9,V11")),
    ),)),
    Task("jigsocket", (Turn(
        'Please use read_project_file on jiglayout.ref. Follow references. '
        'Report only the replacement where socket = "J73".', "J307",
        (("jiglayout.ref", "sockets.dat"), ("sockets.dat", "jigmoves.csv"),
         ("jigmoves.csv", "replacement,socket\nJ73,J37\nJ037,J307\nJ37,J037\nJ307,J73")),
    ),)),
    Task("quarryweight", (Turn(
        "Read loadslip.key using read_project_file and follow references in order. Add "
        "weights marked Z, then deduct the basket once. Return only the integer.", "3052",
        (("loadslip.key", "basketcharge.idx"), ("basketcharge.idx", "basket: 189\nquarryslip.csv"),
         ("quarryslip.csv", "band,weight\nZ,650\nX,554\nZ,346\nZ,702\nV,963\nZ,315\nZ,882\nZ,346\nY,299")),
    ),)),
    Task("planetarium", (Turn(
        "请用 read_project_file 读取放映卡.ref，按顺序跟随链接，算出全部放映和散场结束的时间，"
        "只写 HH:MM。", "22:32", (("放映卡.ref", "18:29 首场开始，共六场\n场次安排.dat"),
                                ("场次安排.dat", "每场 31 分钟，仅两场之间休息 8 分钟\n散场.dat"),
                                ("散场.dat", "全部放映结束后散场需要 17 分钟")),
    ),)),
    Task("ensemble", (Turn(
        "请用 read_project_file 读取演奏单.txt，依次读取链接，只输出按音量降序排列的乐器，用英文逗号分隔。",
        "箫,磬,笙,瑟,鼓,埙,笛", (("演奏单.txt", "舞台布置.ref"), ("舞台布置.ref", "声部次序.ref"),
                            ("声部次序.ref", "乐团音量.csv"),
                            ("乐团音量.csv", "乐器,音量\n笛,96\n笙,105\n鼓,103\n瑟,104\n埙,97\n磬,107\n箫,113")),
    ),)),
    Task("platescan", (Turn(
        'Use read_project_file on contactprint.key. Follow links. '
        'Return only the subject where plate equals "089".', "Field",
        (("contactprint.key", "proofset.dat"), ("proofset.dat", "emulsion.ref"),
         ("emulsion.ref", "glassplates.csv"),
         ("glassplates.csv", "subject,plate\nPlain,98\nHeath,0089\nRidge,89\nField,089\nBrook,098")),
    ),)),
    Task("trekteam", (Turn(
        "打开项目里的踏勘手册.txt，顺着引用逐个读取，告诉我负责午后测绘者的姓，只写一个字。", "莫",
        (("踏勘手册.txt", "分区图.txt"), ("分区图.txt", "山村组.dat"), ("山村组.dat", "测绘轮班.txt"),
         ("测绘轮班.txt", "清晨：陆泉\n午后：莫文星\n傍晚：白小雪")),
    ),)),
    Task("festivalcups", (Turn(
        "Start with festivalcups.log in this project and follow all references sequentially. "
        "How many cups are still available at closing time? Reply with the number alone.", "4249",
        (("festivalcups.log", "47 cartons of 98 and 71 cartons of 67\ndeliveryslip.log"),
         ("deliveryslip.log", "945 more cups delivered\nlunchcups.log"),
         ("lunchcups.log", "2184 used before dinner\neveningcups.log"),
         ("eveningcups.log", "3875 used at dinner; no other changes")),
    ),)),
    Task("intervalfour", (Turn(
        "How many four-element subsets of the integers 2 through 17 have two odd members, "
        "range at most 10 and sum congruent to 3 modulo 7? Just the count.", "58",
    ),)),
    Task("distinctcode", (Turn(
        "四位正整数的四个数字互不相同，首尾两个数字相乘为 18，中间两位之和为 11，百位小于个位。"
        "有几个这样的数？只给数量。", "9",
    ),)),
    Task("zigzagsum", (Turn(
        "Return only the output from this Python code:\n```python\n"
        "a=[7,4,9,6,2,8,1,3,5]\nfor j in range(2,9):a[j]=2*a[j]+a[j-2]-a[j-1]\n"
        "print(sum(a[2::2]))\n```", "227",
    ),)),
    Task("ringlamps", (Turn(
        "圆环上依次有编号 0 至 14 的灯，选 4 盏点亮，任意两盏亮灯不相邻，必须点亮 7 号，"
        "禁止点亮 0 号。有多少种方案？只写整数。", "91",
    ),)),
    Task("fireletters", (Turn(
        "What does Python print? Only the integer.\n```python\ns='fireflies'\n"
        "print(sum(len(set(s[i:j])) for i in range(len(s)) for j in range(i+2,len(s)+1,2)))\n```", "71",
    ),)),
    Task("stagepositions", (Turn(
        "Performers A through F each appear once. C precedes A, A precedes D, F precedes B. "
        "Exactly two performers separate E and C. A and F are not consecutive. How many "
        "lineups are possible? Reply with the integer only.", "7",
    ),)),
    Task("pagenumbers", (Turn(
        "把从 185 到 941（含两端）间所有能被 4 整除但不能被 9 整除的整数写出来，"
        "十进制数字 7 总共会出现多少次？只给答案。", "35",
    ),)),
    Task("orchidtrays", (Turn(
        "Three nurseries need 43 rows of 86, 52 rows of 47 and 39 rows of 51 seedlings. "
        "They share 825 seedlings already. Extra seedlings come in trays of 94. "
        "What is the fewest whole trays needed? Only the integer.", "78",
    ),)),
)


# Held out from calibration of the locally proven choice set. Follow-ups
# use the public previous answer; no oracle is passed to either reader.
CHOICE_READ_TASKS = (
    Task("pollenflux", (
        Turn(
            "Use read_project_file to open pollenhead.dat and follow links. "
            "Give only the median of all integers.", "98",
            (("pollenhead.dat", "87\n102\n79\n98\n122\n116\n91\n62\npollenpart.json"),
             ("pollenpart.json", "[106,127,106,92,85,97,132,69,99]")),
        ),
        Turn(
            "Use read_project_file on pollenadjust.txt. Multiply your previous answer by nine, "
            "then add the file value. Return only the integer.", "1210", (("pollenadjust.txt", "328"),),
        ),
    )),
    Task("ringrenewal", (
        Turn(
            'Call read_project_file on birdrings.key. Follow the link. '
            'Output only newband where oldband = "B17".', "B071",
            (("birdrings.key", "rebanding.csv"),
             ("rebanding.csv", "newband,oldband\nB7,B071\nB17,B71\nB071,B17\nB71,B7")),
        ),
        Turn(
            "Read bandwatch.csv with read_project_file. Return only the species where "
            "band equals the previous answer.", "Finch",
            (("bandwatch.csv", "band,species\nB7,Crane\nB71,Swift\nB17,Kite\nB071,Finch"),),
        ),
    )),
    Task("maptones", (Turn(
        '请用 read_project_file 读取色卡索引.dat，依次读取所有引用，只返回当色号等于"绿黄"时的图例。',
        "丘", (("色卡索引.dat", "地貌符号.csv"),
              ("地貌符号.csv", "图例,底色,色号\n岛,绿黄,湖绿\n堡,湖绿,冰绿\n丘,冰绿,绿黄\n岫,绿黄,黄绿")),
    ),)),
    Task("spindleturns", (Turn(
        "Read spindles.log using read_project_file and follow references in order. "
        "Give only the sum of integers divisible by seven.", "4480",
        (("spindles.log", "413\n184\n146\n-476\n791\n-221\n407\n756\nlathecounts.json"),
         ("lathecounts.json", "[729,826,721,-329,791,369,189,-851,798]")),
    ),)),
    Task("farcast", (Turn(
        "Use read_project_file to read castlist.txt. Follow the reference. "
        "Output only angler with the third highest distance.", "Tess",
        (("castlist.txt", "castmeasure.csv"),
         ("castmeasure.csv", "angler,distance\nMara,606\nJill,616\nVera,631\nKate,619\nRuth,613\nTess,628\nAida,632")),
    ),)),
    Task("rackshift", (Turn(
        'Read shelfentry.idx with read_project_file and follow the chain. '
        'Return only current where previous equals "H.20".', "H.02",
        (("shelfentry.idx", "shelfmove.csv"),
         ("shelfmove.csv", 'previous,current\r\nH.02,I.2\r\nH.2,H.20\r\nI.2,H.2\r\n"H.20","H.02"\r\n')),
    ),)),
    Task("honeyyield", (Turn(
        "Call read_project_file on apiaryguide.txt. Follow links. "
        "Report only hive sorted by yield descending, comma-separated.", "Z,D,F,X,B,C",
        (("apiaryguide.txt", "honeycrop.dat"), ("honeycrop.dat", "hiveweigh.csv"),
         ("hiveweigh.csv", "yield,hive\n975,F\n958,C\n961,B\n979,Z\n969,X\n977,D")),
    ),)),
    Task("parkturn", (Turn(
        '使用 read_project_file 读取园图.ref，按顺序跟随链接，只输出当起点等于"石场"时的终点。',
        "竹林", (("园图.ref", "步道索引.dat"), ("步道索引.dat", "岔路方向.csv"),
                ("岔路方向.csv", "终点,起点\n石场,古井\n南门,竹林\n竹林,石场\n古井,南门")),
    ),)),
    Task("ballast", (
        Turn(
            "请使用 read_project_file 读取压舱一.log。按顺序读取所有引用。只输出全部整数的和。",
            "386", (("压舱一.log", "-712\n432\n650\n-842\n128\n256\n-532\n压舱二.log"),
                    ("压舱二.log", "792\n-321\n118\n676\n457\n-904\n794\n压舱三.json"),
                    ("压舱三.json", "[893,-650,377,656,-278,-946,-658]")),
        ),
        Turn(
            "用 read_project_file 读取卸载量.dat，把上次的答案乘以四再减去文件中的数，只输出整数。",
            "671", (("卸载量.dat", "873"),),
        ),
    )),
    Task("bulbtype", (
        Turn(
            'Please use read_project_file on bulbnote.txt. Follow references in order. '
            'Return only the value of the JSON key "variety" without quotes.', "Aster",
            (("bulbnote.txt", "florist.link"), ("florist.link", "seedstock.json"),
             ("seedstock.json", '{"family":"Azure","variant":"Aspen","variety":"Aster","ancestor":"Amber"}')),
        ),
        Turn(
            "Use read_project_file to open bloomline.csv. Output only finish where "
            "variety equals your previous answer.", "Mist",
            (("bloomline.csv", "finish,variety\nRain,Azure\nHail,Aspen\nMist,Aster\nSnow,Amber"),),
        ),
    )),
    Task("chillhours", (Turn(
        "用 read_project_file 读取温差甲.dat，依次跟随所有引用，只返回大于 -37 的整数的总和。",
        "2386", (("温差甲.dat", "-37\n-119\n842\n-411\n-36\n-108\n-12\n温差乙.dat"),
                 ("温差乙.dat", "-37\n0\n548\n273\n-59\n-99\n温差丙.log"),
                 ("温差丙.log", "88\n151\n-33\n-28\n478\n115")),
    ),)),
    Task("pintrade", (Turn(
        '调用 read_project_file 读取换章卡.txt。依次读取链接。只输出当交出等于"金环"时的收到。',
        "红日", (("换章卡.txt", "纪念章.ref"), ("纪念章.ref", "兑换图.csv"),
                ("兑换图.csv", "交出,收到\n铜星,白月\n红日,铜星\n白月,金环\n金环,红日")),
    ),)),
    Task("notchgrade", (Turn(
        'Please use read_project_file to read notches.idx. Follow references. '
        'Give only gauge where notch equals "N031".', "Q008",
        (("notches.idx", "sizerows.dat"), ("sizerows.dat", "notchsheet.csv"),
         ("notchsheet.csv", "notch,gauge\nN31,Q80\nN031,Q008\nN310,Q8\nN0031,Q08\nN31,Q080")),
    ),)),
    Task("relaynames", (Turn(
        'Read batonstart.ptr using read_project_file and follow links in order. '
        'Report only receiver where sender = "Ivy".', "Mix",
        (("batonstart.ptr", "handoffs.ref"), ("handoffs.ref", "batoncircle.csv"),
         ("batoncircle.csv", "receiver,sender\nArc,Mix\nElm,Arc\nMix,Ivy\nIvy,Elm")),
    ),)),
    Task("linenrolls", (Turn(
        "Use read_project_file on linenrolls.idx. Follow the chain. "
        "Sum lengths marked R, then add the allowance once. Return only the integer.", "3329",
        (("linenrolls.idx", "linenextra.txt"), ("linenextra.txt", "allowance: 107\nlinenlots.csv"),
         ("linenlots.csv", "length,class\n839,R\n568,S\n513,R\n728,R\n712,T\n384,R\n513,R\n245,R\n248,S")),
    ),)),
    Task("planetalks", (Turn(
        "调用 read_project_file 读取讲座单.ref，按顺序读取所有引用，算出全部讲座和签名结束的时刻，"
        "只给 HH:MM。", "20:10", (("讲座单.ref", "15:57 第一场开始，一共七场\n讲座间隔.txt"),
                                ("讲座间隔.txt", "每场24分钟，相邻两场之间休息11分钟\n签名会.txt"),
                                ("签名会.txt", "最后一场结束后立即签名19分钟")),
    ),)),
    Task("fiberorder", (Turn(
        "请使用 read_project_file 读取农圃索引.dat，按顺序读取所有链接，只返回按株高升序排列的作物，用英文逗号分隔。",
        "桑,麦,豆,藤,棉,稻,麻", (("农圃索引.dat", "试验田.txt"), ("试验田.txt", "田垄表.ref"),
                             ("田垄表.ref", "作物记录.csv"),
                             ("作物记录.csv", "作物,株高\n稻,139\n桑,131\n麻,141\n豆,134\n棉,137\n麦,133\n藤,136")),
    ),)),
    Task("cabochon", (Turn(
        'Call read_project_file on gemlog.ref. Follow links in order. '
        'Give only the stone where tray = "0015".', "Opal",
        (("gemlog.ref", "polished.dat"), ("polished.dat", "gemindex.ptr"),
         ("gemindex.ptr", "displaytrays.csv"),
         ("displaytrays.csv", "stone,tray\nGold,15\nRuby,150\nOpal,0015\nJet,151\nJade,015")),
    ),)),
    Task("hallmonitor", (Turn(
        "从项目中打开展厅轮班表.txt，依照文件指示逐个往下读，只告诉我夜间巡馆员的姓（一个字）。", "柯",
        (("展厅轮班表.txt", "乙馆.txt"), ("乙馆.txt", "走廊岗.dat"), ("走廊岗.dat", "巡馆员.txt"),
         ("巡馆员.txt", "白天：江月\n傍晚：金山\n夜间：柯长河")),
    ),)),
    Task("rafflestubs", (Turn(
        "Begin at stubsopen.dat in this project and follow each reference in sequence. How many "
        "raffle tickets are left after both sales? Answer with just the integer.", "4831",
        (("stubsopen.dat", "63 packets of 94, plus 57 packets of 73\nextrastubs.dat"),
         ("extrastubs.dat", "1296 extra tickets arrived\nfridaysale.dat"),
         ("fridaysale.dat", "2837 tickets sold\nsaturdaysale.dat"),
         ("saturdaysale.dat", "3711 more tickets sold, no other changes")),
    ),)),
    Task("spacedthree", (Turn(
        "How many triples of integers 1 <= a < b < c <= 20 satisfy b-a >= 3, c-b >= 3 "
        "and a+b+c congruent to 2 modulo 5? Reply only with the count.", "112",
    ),)),
    Task("daydigits", (Turn(
        "四位正整数的四个数字互不相同，前两位组成的两位数能被6整除，后两位的数字乘积为12，"
        "且千位数字小于个位数字。共有多少个这样的正整数？只给整数。", "9",
    ),)),
    Task("rollingarray", (Turn(
        "Give just the result of this Python program:\n```python\na=[8,1,4,9,7,3,6,5,2]\n"
        "for j in range(1,len(a)-1):a[j]=(3*a[j-1]+a[j]-a[j+1])%19\n"
        "print(sum(i*x for i,x in enumerate(a)))\n```", "300",
    ),)),
    Task("numberedpegs", (Turn(
        "一排木钉编号从1到13，选4个挂画，其中恰好有两个偶数编号，不许选5号，"
        "且不能选相邻两钉。有多少种选择？只写结果。", "46",
    ),)),
    Task("windmillruns", (Turn(
        "What integer does Python print? No explanation.\n```python\ns='windmill'\n"
        "print(sum(i+1 for i in range(len(s)) for j in range(i+1,len(s)+1) if len(set(s[i:j]))==3))\n```", "20",
    ),)),
    Task("seatingcrew", (Turn(
        "In a line of six people A through F, F is before C, who is before B. E precedes D "
        "but cannot be first. Exactly one person separates A and B. How many different "
        "orders are possible? Only the count.", "9",
    ),)),
    Task("pageoccurrences", (Turn(
        "将117到892之间（含两端）能被6整除但不能被5整除的整数用十进制写下来，"
        "总共写了多少个数字3？只写整数。", "24",
    ),)),
    Task("sailrivets", (Turn(
        "A loft needs 48 sets of 93 rivets, 27 sets of 119 and 41 sets of 72. It has 928 "
        "rivets in stock. How many more sealed bags of 87 rivets must it buy at minimum? "
        "Only the integer.", "112",
    ),)),
)


# Held out from graph calibration. The two arms share the same questions,
# file contents and answer keys; only the trial observes the lookup graph.
GRAPH_READ_TASKS = (
    Task("oakwidth", (
        Turn(
            "Call read_project_file on ringwidths.dat. Follow the links in order. "
            "Output only the median of all integers.", "552",
            (("ringwidths.dat", "514\n563\n553\n525\n564\n562\n520\n552\noakcore.json"),
             ("oakcore.json", "[573,572,548,527,551,545,552,566,509]")),
        ),
        Turn(
            "Read trunkgap.log using read_project_file. Multiply the previous answer by five, "
            "then subtract the file value. Output only the integer.", "2341", (("trunkgap.log", "419"),),
        ),
    )),
    Task("floormove", (
        Turn(
            'Use read_project_file to open floorlink.ref. Follow the reference. '
            'Give only the newfloor where oldfloor equals "F80".', "F800",
            (("floorlink.ref", "floorchanges.csv"),
             ("floorchanges.csv", "oldfloor,newfloor\nF08,F80\nF800,F8\nF80,F800\nF8,F08")),
        ),
        Turn(
            "Call read_project_file on floorhall.csv. Give only the hall where "
            "floor equals your previous answer.", "Wren",
            (("floorhall.csv", "hall,floor\nGlen,F80\nLoch,F8\nWren,F800\nLark,F08"),),
        ),
    )),
    Task("hillsigns", (Turn(
        '用 read_project_file 读取林场名录.key，依次跟随引用，只输出当地块等于"岭雪"时的树种。',
        "桐", (("林场名录.key", "样地标牌.csv"),
              ("样地标牌.csv", "曾用名,树种,地块\n岭雪,松,雪岭\n雪岭,柏,雪松\n雪松,桐,岭雪\n岭雪,竹,雪林")),
    ),)),
    Task("pressures", (Turn(
        "Please use read_project_file on cabinvalues.log. Follow links in order. "
        "Return only the sum of integers above 748.", "9224",
        (("cabinvalues.log", "-116\n749\n712\n875\n749\n891\n748\n744\ncabinpress.json"),
         ("cabinpress.json", "[859,815,771,672,-859,868,911,796,940]")),
    ),)),
    Task("paddlescore", (Turn(
        "Read paddlers.ref with read_project_file and follow its link. "
        "Report only the paddler with the second largest score.", "Ines",
        (("paddlers.ref", "paddlestandings.csv"),
         ("paddlestandings.csv", "score,paddler\n325,Pavel\n368,Ines\n347,Nell\n324,Kim\n345,Dirk\n386,Eli\n354,Lane")),
    ),)),
    Task("signalalias", (Turn(
        'Call read_project_file to read signalchain.txt. Follow references. '
        'Give only alias where signal = "S.17".', "S.017",
        (("signalchain.txt", "switchlabels.csv"),
         ("switchlabels.csv", 'alias,signal\r\nS.17,S.71\r\n"S.017","S.17"\r\nS.71,R.17\r\nR.17,S.017\r\n')),
    ),)),
    Task("ferryberth", (Turn(
        "Use read_project_file on harbormaster.ptr. Follow references in order. "
        "Output only berth sorted by draft ascending, comma-separated.", "P,X,U,Q,R,H",
        (("harbormaster.ptr", "berthfile.txt"), ("berthfile.txt", "berthtable.csv"),
         ("berthtable.csv", "berth,draft\nU,354\nX,351\nH,368\nR,360\nP,349\nQ,358")),
    ),)),
    Task("tramloop", (Turn(
        '请用 read_project_file 读取电轨图.dat，按顺序读取引用，只返回当上站等于"谷口"时的下站。',
        "山亭", (("电轨图.dat", "山谷线.ref"), ("山谷线.ref", "电轨次序.csv"),
                ("电轨次序.csv", "下站,上站\n码头,山亭\n山亭,谷口\n新站,码头\n谷口,新站")),
    ),)),
    Task("papertrade", (
        Turn(
            "使用 read_project_file 读取纸行甲.txt。依次跟随所有链接。只返回所有整数的和。",
            "1826", (("纸行甲.txt", "417\n-706\n-813\n718\n499\n113\n647\n纸行乙.txt"),
                     ("纸行乙.txt", "-301\n452\n596\n-491\n824\n-169\n187\n纸行丙.json"),
                     ("纸行丙.json", "[937,217,-865,-763,411,-593,509]")),
        ),
        Turn(
            "请用 read_project_file 读取余纸.txt，把上一轮答案乘八再加上文件里的整数，只返回整数。",
            "15173", (("余纸.txt", "565"),),
        ),
    )),
    Task("inkformula", (
        Turn(
            'Use read_project_file to read inkbatch.ref and follow the references. '
            'Give only the value of JSON key "dye" without quotes.', "Fog",
            (("inkbatch.ref", "inkcodes.txt"), ("inkcodes.txt", "inkrecipe.json"),
             ("inkrecipe.json", '{"blend":"Fawn","dye":"Fog","family":"Flint","origin":"Frost"}')),
        ),
        Turn(
            "Read shades.csv using read_project_file. Return only shade where "
            "dye equals the previous answer.", "Haze",
            (("shades.csv", "dye,shade\nFlint,Dawn\nFawn,Dusk\nFog,Haze\nFrost,Moon"),),
        ),
    )),
    Task("lotremainders", (Turn(
        "请使用 read_project_file 读取线轴甲.txt，依次读取所有链接，只返回不能被八整除的整数的和。",
        "5263", (("线轴甲.txt", "-417\n-616\n563\n901\n384\n847\n-357\n线轴乙.log"),
                 ("线轴乙.log", "919\n-928\n-213\n648\n155\n955\n线轴丙.dat"),
                 ("线轴丙.dat", "-509\n845\n-376\n544\n919\n-928\n655")),
    ),)),
    Task("lakewalk", (Turn(
        '调用 read_project_file 读取湖边路书.txt。按顺序跟随所有引用。只返回当当前景点等于"白塔"时的下个景点。',
        "青岩", (("湖边路书.txt", "水岸方向.ref"), ("水岸方向.ref", "湖边步行.csv"),
                ("湖边步行.csv", "当前景点,下个景点\n石桥,南池\n青岩,石桥\n南池,白塔\n白塔,青岩")),
    ),)),
    Task("printdrawer", (Turn(
        'Read typecase.key with read_project_file and follow references. '
        'Report only the drawer where sort = "R181".', "Z03",
        (("typecase.key", "typemap.ref"), ("typemap.ref", "typefoundry.csv"),
         ("typefoundry.csv", "drawer,sort\nZ30,R118\nZ003,R0118\nZ03,R181\nZ13,R18\nZ030,R118")),
    ),)),
    Task("canoechange", (Turn(
        'Use read_project_file to open canoelist.key. Follow the links. '
        'Return only relief where starter equals "Ash".', "Pine",
        (("canoelist.key", "canoeteam.idx"), ("canoeteam.idx", "reliefcrew.csv"),
         ("reliefcrew.csv", "starter,relief\nSage,Fir\nFir,Ash\nAsh,Pine\nPine,Sage")),
    ),)),
    Task("jarsales", (Turn(
        "Call read_project_file on jarsales.ref. Follow the references in order. "
        "Add amounts marked J, then subtract the refund once. Give only the integer.", "3183",
        (("jarsales.ref", "jarreturns.dat"), ("jarreturns.dat", "refund: 137\njaramounts.csv"),
         ("jaramounts.csv", "type,amount\nJ,810\nW,471\nJ,202\nJ,937\nK,193\nJ,308\nJ,861\nJ,202\nK,308")),
    ),)),
    Task("fieldclass", (Turn(
        "请用 read_project_file 读取野外课.ref，依次读取链接，计算上课和返程全部结束的时刻，"
        "只写 HH:MM。", "15:19", (("野外课.ref", "10:46开始，连续上五节课\n课程间隔.log"),
                                ("课程间隔.log", "每节39分钟，两节之间休息13分钟\n返程安排.dat"),
                                ("返程安排.dat", "最后一节结束立即返程，路上26分钟")),
    ),)),
    Task("fruitmass", (Turn(
        "调用 read_project_file 读取果园单.ref，依次跟随所有链接，只输出按重量降序排列的水果，用英文逗号分隔。",
        "梨,桃,柚,杏,橙,枣,梅", (("果园单.ref", "鲜果测量.dat"), ("鲜果测量.dat", "称重索引.txt"),
                             ("称重索引.txt", "鲜果重量.csv"),
                             ("鲜果重量.csv", "重量,水果\n220,橙\n247,梨\n231,柚\n219,枣\n239,桃\n213,梅\n226,杏")),
    ),)),
    Task("powders", (Turn(
        'Please use read_project_file on bagstock.txt. Follow links. '
        'Output only powder where sack equals "007".', "Sand",
        (("bagstock.txt", "bagroute.ref"), ("bagroute.ref", "labpacks.key"),
         ("labpacks.key", "powderstore.csv"),
         ("powderstore.csv", "sack,powder\n7,Clay\n070,Chalk\n07,Flour\n007,Sand\n700,Lime")),
    ),)),
    Task("pitstaff", (Turn(
        "打开项目中的乐池值班单.txt，逐个读取所指的文件。彩排时负责调音的人姓什么？只写一个字。", "卓",
        (("乐池值班单.txt", "幕后分工.txt"), ("幕后分工.txt", "弦乐组.dat"), ("弦乐组.dat", "调音值班.txt"),
         ("调音值班.txt", "排练前：胡蓉\n彩排时：卓明哲\n开演后：何枫")),
    ),)),
    Task("envelopes", (Turn(
        "Start from pouchcount.log in the project and follow all the references one by one. "
        "How many envelopes remain at day's end? Give only the number.", "4656",
        (("pouchcount.log", "59 boxes of 83 plus 46 boxes of 87\npoucharrival.log"),
         ("poucharrival.log", "890 more envelopes arrived\npouchmorning.log"),
         ("pouchmorning.log", "2529 mailed before lunch\npouchclosing.log"),
         ("pouchclosing.log", "2604 mailed after lunch; no other changes")),
    ),)),
    Task("triplegaps", (Turn(
        "For integers 2 <= a < b < c <= 19, how many triples satisfy b-a <= 4, c-b <= 4 "
        "and a+b+c divisible by 6? Just the count.", "39",
    ),)),
    Task("distinctproducts", (Turn(
        "四位正整数的四个数字互不相同，千位和百位数字之积为24，十位和个位数字之和为9，"
        "且个位数字大于百位数字。这样的数有多少个？只写数量。", "11",
    ),)),
    Task("backupdates", (Turn(
        "Return only the integer this Python program prints.\n```python\na=[5,8,9,4,7,2,1,3,6]\n"
        "for j in reversed(range(7)):a[j]=(4*a[j+1]+a[j]-a[j+2])%23\nprint(sum(a[::2]))\n```", "68",
    ),)),
    Task("galleryhooks", (Turn(
        "一排挂钩从1到15依次编号，选4个挂灯，不能有相邻的挂钩同时被选。必须选4号，"
        "且不能选11号。共有多少种选法？只给数字。", "98",
    ),)),
    Task("cascadeends", (Turn(
        "What integer does Python print? Just the answer.\n```python\ns='cascades'\n"
        "print(sum(j-i for i in range(len(s)) for j in range(i+1,len(s)+1) if s[i]==s[j-1]))\n```", "22",
    ),)),
    Task("canoeorder", (Turn(
        "Six people A through F each leave once. A leaves before C, C before E and F before D. "
        "Exactly two people leave between B and F. D is not last. How many departure orders "
        "are possible without ties? Only the count.", "8",
    ),)),
    Task("blockplates", (Turn(
        "把149至963（含两端）内能被7整除但不能被4整除的整数全部写成十进制，"
        "一共写了几次数字2？只输出答案。", "24",
    ),)),
    Task("leaflets", (Turn(
        "An event needs 62 packs of 79 leaflets, 43 packs of 62 and 31 packs of 88. "
        "There are 791 leaflets in stock. Extra leaflets ship in bundles of 103. "
        "How many whole bundles must be ordered at minimum? Only the number.", "93",
    ),)),
)

# Independent holdout for binding answers to read evidence. Never use
# these cases for calibration, effort routing or relation recognition.
BINDING_READ_TASKS = (
    Task("frostdepth", (
        Turn(
            "Use read_project_file to read frostcore.log and follow the links. "
            "Report only the minimum of all integers.", "-892",
            (("frostcore.log", "918\n-804\n779\n936\n-871\n908\n-803\nfrostdepth.json"),
             ("frostdepth.json", "[-892,-820,851,778,941,-883]")),
        ),
        Turn(
            "Call read_project_file on groundbias.txt. Multiply your previous answer by three "
            "and add the file value. Give only the integer.", "-1943", (("groundbias.txt", "733"),),
        ),
    )),
    Task("codeexchange", (
        Turn(
            'Read kilnroute.ptr using read_project_file and follow the reference. '
            'Return only replacement where former = "C61".', "C061",
            (("kilnroute.ptr", "kilnstamps.csv"),
             ("kilnstamps.csv", "replacement,former\nC61,C610\nC16,C061\nC061,C61\nC610,C16")),
        ),
        Turn(
            "Use read_project_file on glazeindex.csv. Output only the finish where "
            "stamp equals the previous answer.", "sage",
            (("glazeindex.csv", "stamp,finish\nC610,plum\nC16,fern\nC61,oat\nC061,sage"),),
        ),
    )),
    Task("nurserygrove", (Turn(
        '请使用 read_project_file 读取育苗分册.txt。依次读取所有引用。只返回当园区等于"晴桥"时的苗木。',
        "云杉", (("育苗分册.txt", "园地名册.csv"),
               ("园地名册.csv", "苗木,邻区,园区\n白蜡,雨桥,晴坡\n冷杉,晴桥,雨坡\n红杉,晴桥,雨桥\n云杉,晴坡,晴桥")),
    ),)),
    Task("pittemperatures", (Turn(
        "Call read_project_file on pitdegrees.dat. Follow the references in order. "
        "Give only the sum of integers below 481.", "1119",
        (("pitdegrees.dat", "-617\n481\n479\n-619\n632\n481\n480\n487\npitlast.json"),
         ("pitlast.json", "[619,508,479,441,483,476,482,781]")),
    ),)),
    Task("threadlength", (Turn(
        "Use read_project_file to open threadcard.ref. Follow links. "
        "Output only the weaver with the third smallest length.", "Nico",
        (("threadcard.ref", "loomlog.csv"),
         ("loomlog.csv", "weaver,length\nGus,880\nMiro,803\nIva,811\nEna,779\nBo,834\nNico,804")),
    ),)),
    Task("notchlabel", (Turn(
        'Use read_project_file on notchnames.ptr. Follow its reference. '
        'Give only current where retired equals "N.80".', "N.8",
        (("notchnames.ptr", "notchrenames.csv"),
         ("notchrenames.csv", 'retired,current\r\nN.08,N.80\r\nN.8,N.008\r\n"N.80","N.8"\r\nN.008,N.08\r\n')),
    ),)),
    Task("panelangles", (Turn(
        "Read heliostat.ref with read_project_file and follow references. "
        "Return only panel sorted by angle descending, comma-separated.", "Z,V,K,S,L,F",
        (("heliostat.ref", "solarmap.ptr"), ("solarmap.ptr", "solarangle.csv"),
         ("solarangle.csv", "angle,panel\n961,V\n946,K\n914,F\n916,L\n941,S\n964,Z")),
    ),)),
    Task("workrelay", (Turn(
        '请用 read_project_file 读取交接引导.dat。按顺序跟随引用。只输出当交班组等于"溪岸"时的接班组。',
        "枫林", (("交接引导.dat", "交班索引.txt"), ("交班索引.txt", "当周交接.csv"),
               ("当周交接.csv", "接班组,交班组\n晨光,晚霞\n溪岸,晨光\n晚霞,枫林\n枫林,溪岸")),
    ),)),
    Task("bayheight", (
        Turn(
            "调用 read_project_file 读取汐位甲.log，依次读取链接，只输出全部整数的中位数。",
            "638", (("汐位甲.log", "638\n691\n638\n622\n624\n汐位乙.log"),
                    ("汐位乙.log", "-633\n669\n681\n628\n647\n汐位丙.json"),
                    ("汐位丙.json", "[639,604,677,660,630]")),
        ),
        Turn(
            "用 read_project_file 读取水位标尺.txt，把上次答案乘以七再减去本次文件中的数，只输出整数。",
            "4132", (("水位标尺.txt", "334"),),
        ),
    )),
    Task("boardpieces", (
        Turn(
            'Call read_project_file to open pieceref.log. Follow links in order. '
            'Return only the value of the JSON key "dealer" without quotes.', "Onyx",
            (("pieceref.log", "inlay.ptr"), ("inlay.ptr", "inlays.json"),
             ("inlays.json", '{"rear":"Topaz","front":"Amber","dealer":"Onyx"}')),
        ),
        Turn(
            "Use read_project_file on trays.csv. Report only tray where "
            "inlay = your previous answer.", "Delta",
            (("trays.csv", "tray,inlay\nGolf,Amber\nEcho,Topaz\nDelta,Onyx\nBravo,Jet"),),
        ),
    )),
    Task("rackweights", (Turn(
        "使用 read_project_file 读取台秤一.dat，按顺序跟随所有引用，只返回能被九整除的整数的总和。",
        "1116", (("台秤一.dat", "319\n128\n144\n231\n327\n-315\n台秤二.dat"),
                 ("台秤二.dat", "318\n405\n237\n234\n198\n153\n台秤三.dat"),
                 ("台秤三.dat", "-108\n93\n321\n-216\n216\n405")),
    ),)),
    Task("giftexchange", (Turn(
        '用 read_project_file 读取赠礼安排.ref，依次跟随所有链接，只返回当赠送者等于"铜铃"时的接收者。',
        "纸鹤", (("赠礼安排.ref", "嘉宾引文.txt"), ("嘉宾引文.txt", "礼物名单.csv"),
               ("礼物名单.csv", "赠送者,接收者\n红叶,青灯\n青灯,铜铃\n铜铃,纸鹤\n纸鹤,红叶")),
    ),)),
    Task("hubdirections", (Turn(
        'Call read_project_file on crateplan.txt. Follow the chain. '
        'Output only the gate where crate = "M037".', "North",
        (("crateplan.txt", "cratemap.key"), ("cratemap.key", "crategate.csv"),
         ("crategate.csv", "crate,gate\nM0037,South\nM37,West\nM370,East\nM037,North")),
    ),)),
    Task("seedcycle", (Turn(
        'Use read_project_file on saplings.log. Follow the references. '
        'Report only successor where predecessor equals "Cedar".', "Alder",
        (("saplings.log", "treemap.idx"), ("treemap.idx", "plantrotation.csv"),
         ("plantrotation.csv", "successor,predecessor\nCedar,Maple\nMaple,Birch\nBirch,Alder\nAlder,Cedar")),
    ),)),
    Task("batchfee", (Turn(
        "Use read_project_file to read mosaics.ref. Follow links. "
        "Sum charges marked R, then deduct the rebate once. Return only the integer.", "1614",
        (("mosaics.ref", "rebatefile.dat"), ("rebatefile.dat", "rebate: 218\nmosaicfees.csv"),
         ("mosaicfees.csv", "code,charges\nR,317\nT,431\nR,431\nR,276\nK,812\nR,317\nR,491\nT,317")),
    ),)),
    Task("rehearsalend", (Turn(
        "请用 read_project_file 读取合唱安排.txt，依次读取引用，求排练和整理全部结束的时刻。只写 HH:MM。",
        "14:18", (("合唱安排.txt", "07:53开始，六轮排练\n排练时长.txt"),
                  ("排练时长.txt", "每轮42分钟，相邻两轮之间休息17分钟\n场地收尾.log"),
                  ("场地收尾.log", "最后一轮后再花48分钟整理")),
    ),)),
    Task("sailrank", (Turn(
        "请调用 read_project_file 读取帆船引导.key。按顺序读取引用。只输出按时长升序排列的船名，用英文逗号分隔。",
        "风,云,林,虹,湖,峰,荷", (("帆船引导.key", "帆船分场.ref"), ("帆船分场.ref", "赛程位置.dat"),
                           ("赛程位置.dat", "帆船用时.csv"),
                           ("帆船用时.csv", "船名,时长\n虹,712\n荷,721\n林,711\n云,708\n湖,714\n峰,717\n风,704")),
    ),)),
    Task("scentbottles", (Turn(
        'Read scentcase.idx using read_project_file and follow the links. '
        'Return only scent where vial equals "0005".', "Poppy",
        (("scentcase.idx", "scentshelf.dat"), ("scentshelf.dat", "scentlist.ref"),
         ("scentlist.ref", "vialid.csv"), ("vialid.csv", "scent,vial\nKelp,05\nPoppy,0005\nRose,5\nMint,005")),
    ),)),
    Task("halllights", (Turn(
        "从项目里的灯光值班卡.dat 出发，逐个读完它指向的文件。演出中负责调光的人姓什么？只答姓。",
        "唐", (("灯光值班卡.dat", "值班索引.log"), ("值班索引.log", "舞台分区.txt"), ("舞台分区.txt", "灯控分工.txt"),
              ("灯控分工.txt", "装台：卢燕\n演出中：唐松\n撤场：王亭")),
    ),)),
    Task("posterbins", (Turn(
        "In the project start at printbin.txt and follow each file link one at a time. "
        "How many posters are left after the last dispatch? Just the number.", "4457",
        (("printbin.txt", "47 sleeves of 92 and 58 sleeves of 71\nprintin.txt"),
         ("printin.txt", "another 1736 received\nprintday.txt"), ("printday.txt", "3804 sent\nprintnight.txt"),
         ("printnight.txt", "1917 sent; no more changes")),
    ),)),
    Task("fourcuts", (Turn(
        "How many integer quadruples 1 <= a < b < c < d <= 16 have b-a >= 2, d-c >= 2 and "
        "a+b+c+d congruent to 2 modulo 5? Return the count alone.", "200",
    ),)),
    Task("drumsigns", (Turn(
        "有多少个四位正整数的四位数字互不相同，千位与个位之和为12，百位与十位之积为18，"
        "而且千位大于十位？只写数目。", "10",
    ),)),
    Task("rollerbands", (Turn(
        "Give only the number printed by Python.\n~~~python\nx=[4,3,11,7,1,8,2,9]\n"
        "for i in range(2,8): x[i]=(x[i-1]+3*x[i-2]-x[i])%19\nprint(sum(x[1::2]))\n~~~", "32",
    ),)),
    Task("tentpitch", (Turn(
        "1 到 17 号营位选 5 个，不能选相邻的两个，必须含 9 号，且不能含 5 号和 14 号。"
        "有多少种选法？只输出数字。", "194",
    ),)),
    Task("varyletters", (Turn(
        "How many nonempty contiguous substrings of 'rearrange' contain exactly three distinct letters? "
        "Count positions separately. Return just the count.", "12",
    ),)),
    Task("tubeseats", (Turn(
        "Six players A through F sit in a row, one seat each. E is left of A, A is left of B, F is "
        "left of C, exactly one person is between C and D, and A is not in seat four from the left. "
        "How many arrangements? Give only the count.", "12",
    ),)),
    Task("roadplates", (Turn(
        "把238到1386（两端都算）之间所有能被6整除却不能被5整除的整数各写一次，"
        "数字6共出现多少次？只写结果。", "68",
    ),)),
    Task("ribbonreels", (Turn(
        "A studio needs 89 sets of 41 ribbons, 52 sets of 86 and 23 sets of 75. It has 1968 spare ribbons. "
        "Each new reel makes 84 ribbons. Minimum whole reels to buy? Give only the number.", "94",
    ),)),
)

# Frozen comparison of generation-time citations and serial file reads.
# Not training inputs for the verifier, effort policy or request preflight.
CITATION_READ_TASKS = (
    Task("vaultclearance", (
        Turn(
            "Use read_project_file on archheights.dat. Follow the references. "
            "Give only the maximum of all integers.", "427",
            (("archheights.dat", "-195\n-222\n7\n413\n426\n144\narchwest.json"),
             ("archwest.json", "[418,427,420,9,416,427,422]")),
        ),
        Turn(
            "Call read_project_file on safetygap.dat. Multiply the previous answer by nine, "
            "then subtract the file value. Return only the integer.", "3254", (("safetygap.dat", "589"),),
        ),
    )),
    Task("tuningchairs", (
        Turn(
            'Use read_project_file to open podium.list and follow the link. '
            'Give only assigned where ticket equals "K9".', "K8",
            (("podium.list", "chairdraw.csv"),
             ("chairdraw.csv", "ticket,assigned\nK4,K5\nK8,K2\nK9,K8\nK2,K4\nK5,K9")),
        ),
        Turn(
            "Use read_project_file on woodwinds.csv. Return only instrument where chair "
            "equals your previous answer.", "Oboe",
            (("woodwinds.csv", "chair,instrument\nK5,Drum\nK8,Oboe\nK4,Horn\nK2,Harp"),),
        ),
    )),
    Task("wallpaint", (Turn(
        '请调用 read_project_file 读取粉刷分工.txt。按顺序跟随引用。只返回当位置等于"东廊"时的色号。',
        "青灰", (("粉刷分工.txt", "立面.csv"),
               ("立面.csv", "色号,样板,位置\n湖蓝,东廊,西廊\n藏蓝,西廊,西窗\n青灰,东窗,东廊\n宝蓝,东廊,东窗")),
    ),)),
    Task("boredepths", (Turn(
        "Call read_project_file to read bores.ref. Follow the chain. "
        "Report only the sum of integers above 157.", "1806",
        (("bores.ref", "-11\n102\n196\n102\n73\n293\n157\n502\nborefinish.json"),
         ("borefinish.json", "[50,185,191,272,124,167,121]")),
    ),)),
    Task("clayforms", (Turn(
        "Read claylog.txt using read_project_file and follow its reference. "
        "Output only artist with the second largest volume.", "Vie",
        (("claylog.txt", "clayvolume.csv"),
         ("clayvolume.csv", "volume,artist\n611,Vee\n593,Jay\n597,Tao\n602,Jin\n603,Vie\n599,Eko")),
    ),)),
    Task("switchlabels", (Turn(
        'Call read_project_file on exchange.log. Follow links in order. '
        'Return only newcode where oldcode = "J-09".', "J-90",
        (("exchange.log", "switchtags.csv"),
         ("switchtags.csv", 'newcode,oldcode\r\nJ-009,J-9\r\nJ-90,"J-09"\r\nJ-09,J-009\r\nJ-9,J-90\r\n')),
    ),)),
    Task("kitecourse", (Turn(
        "Use read_project_file on kiteplan.ref. Follow the references in order. "
        "Report only kite sorted by delay ascending, comma-separated.", "L,S,J,H,Q,F,N",
        (("kiteplan.ref", "kitestart.ptr"), ("kitestart.ptr", "kitetimes.csv"),
         ("kitetimes.csv", "kite,delay\nQ,412\nJ,401\nH,404\nL,394\nF,426\nN,442\nS,399")),
    ),)),
    Task("shorewalk", (Turn(
        '使用 read_project_file 读取海滨线路.ref，依次跟随链接，只输出当起点等于"湿地"时的终点。',
        "石岸", (("海滨线路.ref", "海滨指南.txt"), ("海滨指南.txt", "岸边路径.csv"),
               ("岸边路径.csv", "终点,起点\n湿地,盐滩\n石岸,湿地\n沙丘,石岸\n盐滩,沙丘")),
    ),)),
    Task("chimepitches", (
        Turn(
            "请用 read_project_file 读取编钟甲.log。依次读取所有引用。只返回全部整数的中位数。",
            "70", (("编钟甲.log", "65\n70\n71\n79\n85\n86\n编钟乙.log"),
                   ("编钟乙.log", "67\n74\n59\n69\n63\n66\n编钟丙.json"),
                   ("编钟丙.json", "[60,79,72,72,64]")),
        ),
        Turn(
            "用 read_project_file 读取共振系数.txt，把上一轮的答案乘八再加上文件里的整数，只返回整数。",
            "1013", (("共振系数.txt", "453"),),
        ),
    )),
    Task("jewellamp", (
        Turn(
            'Use read_project_file to open gemlamp.ref and follow the links. '
            'Give only the value of JSON key "pendant" without quotes.', "Garnet",
            (("gemlamp.ref", "sculpture.idx"), ("sculpture.idx", "lampcolors.json"),
             ("lampcolors.json", '{"shade":"Quartz","pendant":"Garnet","base":"Jade"}')),
        ),
        Turn(
            "Call read_project_file on themedglass.csv. Give only the theme where "
            "mineral = the previous answer.", "Sunset",
            (("themedglass.csv", "theme,mineral\nDusk,Jade\nDawn,Agate\nNoon,Quartz\nSunset,Garnet"),),
        ),
    )),
    Task("wallblocks", (Turn(
        "请用 read_project_file 读取砌块码甲.txt，按顺序读取所有链接，只输出能被八整除的整数的总和。",
        "1984", (("砌块码甲.txt", "544\n71\n-240\n214\n389\n512\n砌块码乙.txt"),
                 ("砌块码乙.txt", "0\n-134\n432\n285\n512\n砌块码丙.txt"),
                 ("砌块码丙.txt", "88\n198\n-66\n136\n306")),
    ),)),
    Task("stagecues", (Turn(
        '用 read_project_file 读取序幕索引.ptr，依次读取引用，只返回当提示等于"钟声"时的音效。',
        "风声", (("序幕索引.ptr", "声场表.ref"), ("声场表.ref", "舞台提示.csv"),
               ("舞台提示.csv", "提示,音效\n和弦,钟声\n钟声,风声\n雨声,和弦\n鼓点,雨声\n风声,鼓点")),
    ),)),
    Task("pressedleaf", (Turn(
        'Use read_project_file on folios.txt. Follow the links. '
        'Give only specimen where sheet equals "B.12".', "Moss",
        (("folios.txt", "leafatlas.ptr"), ("leafatlas.ptr", "leaves.csv"),
         ("leaves.csv", "specimen,sheet\nFern,B.012\nPine,B.120\nIvy,B12\nMoss,B.12")),
    ),)),
    Task("teamgifts", (Turn(
        'Read parcel.idx with read_project_file and follow the chain. '
        'Report only recipient where sender = "Nile".', "Opal",
        (("parcel.idx", "parcelweek.txt"), ("parcelweek.txt", "deskdrop.csv"),
         ("deskdrop.csv", "sender,recipient\nJazz,Pine\nNile,Opal\nOpal,Jazz\nPine,Nile")),
    ),)),
    Task("linenamount", (Turn(
        "Call read_project_file on linenorder.in. Follow references. "
        "Add only metres marked L, then add the reserve once. Return only the integer.", "1285",
        (("linenorder.in", "linenmargin.txt"), ("linenmargin.txt", "reserve: 159\nlinens.csv"),
         ("linens.csv", "code,metres\nL,273\nS,241\nL,318\nL,411\nK,273\nL,-117\nS,159\nL,241")),
    ),)),
    Task("labday", (Turn(
        "请用 read_project_file 读取陶艺日程.txt，依次读取引用，求全部制作和清洁完成的时间。只写 HH:MM。",
        "16:03", (("陶艺日程.txt", "11:17开始，共五轮制作\n制作时长.ref"),
                  ("制作时长.ref", "每轮41分钟，相邻两轮间休息13分钟\n清洁说明.log"),
                  ("清洁说明.log", "最后一轮结束后清洁29分钟")),
    ),)),
    Task("flowercontest", (Turn(
        "调用 read_project_file 读取插花赛.dat。按顺序跟随所有链接。只返回按得分降序排列的作品，用英文逗号分隔。",
        "泉,柳,梅,荷,鸢,杏,砾,鹤", (("插花赛.dat", "作品编号.txt"), ("作品编号.txt", "花展索引.ptr"),
                             ("花展索引.ptr", "决赛成绩.csv"),
                             ("决赛成绩.csv", "作品,得分\n砾,361\n泉,399\n荷,390\n杏,364\n梅,391\n柳,398\n鹤,357\n鸢,386")),
    ),)),
    Task("herbpack", (Turn(
        'Use read_project_file to read herborders.txt. Follow links. '
        'Output only herb where lot = "060".', "Basil",
        (("herborders.txt", "herbdispatch.ref"), ("herbdispatch.ref", "herbpacks.idx"),
         ("herbpacks.idx", "herbdefs.csv"), ("herbdefs.csv", "lot,herb\n6,Yarrow\n006,Thyme\n600,Cumin\n060,Basil\n06,Sage")),
    ),)),
    Task("dyecrew", (Turn(
        "从染布工单.txt 开始按每个引用逐一读完后续文件。谁负责晾晒？只答姓。",
        "阮", (("染布工单.txt", "染布索引.ptr"), ("染布索引.ptr", "布料工序.txt"), ("布料工序.txt", "工序班组.txt"),
              ("工序班组.txt", "浸泡：江琴\n漂洗：郭佳\n晾晒：阮叶\n折叠：叶岚")),
    ),)),
    Task("potterystock", (Turn(
        "In the project follow the references from glazecount.dat one at a time. "
        "How many tiles are still in stock? Give only the number.", "6279",
        (("glazecount.dat", "53 pallets of 116 each\nglazefirst.txt"),
         ("glazefirst.txt", "1742 shipped\nglazethen.log"), ("glazethen.log", "36 pallets of 94 received\nglazecurrent.log"),
         ("glazecurrent.log", "another 1511 shipped")),
    ),)),
    Task("thintriangles", (Turn(
        "Count integer triples 1 <= a < b < c <= 23 which form triangles, have perimeter divisible by 4, "
        "and satisfy c - a <= 10. No degenerate triangles. Return only the count.", "131",
    ),)),
    Task("digitmirrors", (Turn(
        "有多少个五位正整数是回文数，恰好使用三个不同的数字，且各位数之和为19？只输出个数。", "27",
    ),)),
    Task("pebblequeue", (Turn(
        "Give only the integer printed by Python.\n~~~python\nq=[8,3,2,7,5,1,4]\n"
        "for _ in range(11): q.append((q[0]+2*q[3])%17); q.pop(0)\nprint(sum(q[::2]))\n~~~", "41",
    ),)),
    Task("orchardrows", (Turn(
        "编号1到15的树中选4棵，两棵编号为奇数，两棵为偶数，不允许任何相邻编号。只写选法总数。", "150",
    ),)),
    Task("riverwords", (Turn(
        "How many contiguous substrings of 'mississippi' contain exactly two i letters and at least "
        "one p? Different positions count separately. Return only the count.", "9",
    ),)),
    Task("boatlanes", (Turn(
        "A to G occupy lanes 1 to 7 in some order. F precedes D, D precedes B, C precedes G. "
        "A and E are three lanes apart (indices differ by 3), G is not at an end and A precedes B. "
        "Count possible orders; only the integer.", "45",
    ),)),
    Task("housecounts", (Turn(
        "从101到999（含端点）中，恰有两种不同数字且能被7整除但不能被3整除的整数有多少个？只写答案。", "26",
    ),)),
    Task("leafletprint", (Turn(
        "Orders are 136 lots of 59, 217 lots of 51 and 91 lots of 27 leaflets. There are 1643 usable "
        "spares. Each new sheet produces 186 leaflets but 7 are lost on every sheet. "
        "Minimum new sheets needed? Give only the number.", "112",
    ),)),
)

# Held out from calibration. Compare serial reads with a query-derived
# citation template, including ambiguous directions and near-identical keys.
ANCHOR_READ_TASKS = (
    Task("reedlength", (
        Turn(
            "Call read_project_file to open stalks.dat and follow the links. "
            "Output only the minimum of all integers.", "45",
            (("stalks.dat", "135\n114\n58\n47\n177\n62\n50\nstalktips.json"),
             ("stalktips.json", "[53,45,52,49,46,155,103]")),
        ),
        Turn(
            "Use read_project_file on reedbase.txt. Multiply your previous answer by six, "
            "then add the file value. Give only the integer.", "1008", (("reedbase.txt", "738"),),
        ),
    )),
    Task("greenhousemove", (
        Turn(
            'Read trayplan.ref using read_project_file and follow its link. '
            'Report only destination where tray equals "T07".', "T70",
            (("trayplan.ref", "trayshift.csv"),
             ("trayshift.csv", "destination,tray\nT007,T70\nT71,T7\nT7,T007\nT07,T71\nT70,T07")),
        ),
        Turn(
            "Call read_project_file to open growbeds.csv. Give only plant where "
            "bed equals your previous answer.", "Iris",
            (("growbeds.csv", "plant,bed\nPeony,T71\nIris,T70\nDaisy,T07\nViolet,T7"),),
        ),
    )),
    Task("craftinlay", (Turn(
        '请使用 read_project_file 读取镶嵌图样.ref，依次跟随引用，只输出当花样等于"云纹"时的材料。',
        "白瓷", (("镶嵌图样.ref", "工艺清单.csv"),
               ("工艺清单.csv", "花样,底纹,材料\n云影,云纹,黄铜\n云纹,云影,白瓷\n水纹,云纹,琉璃\n云朵,水纹,黑陶")),
    ),)),
    Task("gaugechanges", (Turn(
        "Use read_project_file on gaugeold.log. Follow references in order. "
        "Give only the sum of integers below 85.", "185",
        (("gaugeold.log", "155\n84\n79\n-44\n202\n12\n256\n61\ngaugenew.json"),
         ("gaugenew.json", "[6,135,11,-31,141,85,7,99]")),
    ),)),
    Task("ribbonweave", (Turn(
        "Read looms.idx with read_project_file and follow the link. "
        "Report only weaver with the third smallest length.", "Yen",
        (("looms.idx", "weaverdist.csv"),
         ("weaverdist.csv", "weaver,length\nLoa,648\nRin,615\nMiu,602\nRem,611\nIna,608\nYen,610")),
    ),)),
    Task("decalswap", (Turn(
        'Use read_project_file to open badgefiles.ptr and follow the chain. '
        'Output only decal where badge = "D.01".', "D.10",
        (("badgefiles.ptr", "badgelabels.csv"),
         ("badgelabels.csv", 'badge,decal\r\n"D.01",D.10\r\nD01,D.001\r\nD.1,D01\r\nD.10,D.1\r\nD.001,D.01\r\n')),
    ),)),
    Task("cycleclimb", (Turn(
        "Call read_project_file on cyclehills.idx. Follow the links in order. "
        "Give only rider sorted by seconds ascending, comma-separated.", "H,K,C,V,B,M,F",
        (("cyclehills.idx", "hillclimb.txt"), ("hillclimb.txt", "cyclists.csv"),
         ("cyclists.csv", "seconds,rider\n174,B\n161,C\n179,F\n146,H\n159,K\n176,M\n167,V")),
    ),)),
    Task("townrelay", (Turn(
        '请用 read_project_file 读取接力起始.txt。按顺序读取所有链接。只返回当交棒点等于"灯亭"时的接棒点。',
        "书院", (("接力起始.txt", "接力索引.ref"), ("接力索引.ref", "接力交接.csv"),
               ("接力交接.csv", "交棒点,接棒点\n钟楼,长亭\n灯塔,钟楼\n灯亭,书院\n书院,灯塔\n长亭,灯亭")),
    ),)),
    Task("terracetiles", (
        Turn(
            "调用 read_project_file 读取阶砖北.dat，按顺序跟随引用，只输出所有整数的中位数。",
            "209", (("阶砖北.dat", "194\n224\n215\n178\n208\n216\n阶砖中.dat"),
                    ("阶砖中.dat", "202\n201\n173\n211\n220\n223\n阶砖南.json"),
                    ("阶砖南.json", "[209,197,213,173,226]")),
        ),
        Turn(
            "请用 read_project_file 读取阶砖余量.txt，把上次的回答乘以七再减去文件中的数，只输出整数。",
            "1072", (("阶砖余量.txt", "391"),),
        ),
    )),
    Task("canoetimber", (
        Turn(
            'Call read_project_file to read boatyard.lst. Follow the links. '
            'Return only the value of the JSON key "gunwale" without quotes.', "Willow",
            (("boatyard.lst", "canoeforms.ptr"), ("canoeforms.ptr", "canoeplan.json"),
             ("canoeplan.json", '{"paddle":"Ash","keel":"Maple","gunwale":"Willow","seat":"Cedar"}')),
        ),
        Turn(
            "Use read_project_file on timbercoats.csv. Output only finish where "
            "wood = the previous answer.", "Coral",
            (("timbercoats.csv", "wood,finish\nCedar,Lime\nAsh,Pearl\nWillow,Coral\nMaple,Sand"),),
        ),
    )),
    Task("weighbridge", (Turn(
        "用 read_project_file 读取过磅早.txt，依次跟随所有链接，只返回能被九整除的整数的和。",
        "585", (("过磅早.txt", "27\n288\n543\n191\n457\n-189\n过磅午.txt"),
                ("过磅午.txt", "-72\n302\n557\n108\n117\n过磅晚.txt"),
                ("过磅晚.txt", "99\n119\n0\n581\n164\n207")),
    ),)),
    Task("depotdiversion", (Turn(
        '使用 read_project_file 读取库房调度.ref。依次跟随所有引用。只输出当原库等于"东仓"时的新库。',
        "东站", (("库房调度.ref", "库房分区.txt"), ("库房分区.txt", "移库表.csv"),
               ("移库表.csv", "新库,原库\n东库,西仓\n南仓,东库\n东仓,南仓\n东站,东仓\n西仓,东站")),
    ),)),
    Task("bulbsets", (Turn(
        'Call read_project_file to open nurserymap.txt. Follow references. '
        'Return only flower where bundle equals "008".', "Tulip",
        (("nurserymap.txt", "bulbkey.ref"), ("bulbkey.ref", "nurserysets.csv"),
         ("nurserysets.csv", 'flower,bundle\nPoppy,080\nLilac,8\nRose,0080\nTulip,"008"\nPansy,08')),
    ),)),
    Task("wagonloop", (Turn(
        'Read wagonlist.ptr using read_project_file and follow the references in order. '
        'Give only successor where wagon = "X-04".', "X-40",
        (("wagonlist.ptr", "freightloops.idx"), ("freightloops.idx", "wagonpath.csv"),
         ("wagonpath.csv", "wagon,successor\nX-40,X-004\nX-4,X-04\nX-04,X-40\nX-004,X-4")),
    ),)),
    Task("yarnadjust", (Turn(
        "Use read_project_file on spools.ref and follow links. "
        "Sum only grams marked R, then add the allowance once. Give only the integer.", "1212",
        (("spools.ref", "spareyarn.dat"), ("spareyarn.dat", "allowance: 287\nyarntable.csv"),
         ("yarntable.csv", "code,grams\nW,451\nR,495\nR,138\nW,387\nS,105\nR,364\nW,429\nR,-72")),
    ),)),
    Task("natatorium", (Turn(
        "请调用 read_project_file 读取泳馆安排.txt，依次跟随引用，求全部比赛和颁奖结束的时间。只写 HH:MM。",
        "12:34", (("泳馆安排.txt", "07:49开赛，有六场比赛\n赛场说明.ref"),
                  ("赛场说明.ref", "每场37分钟，相邻两场之间间隔9分钟\n颁奖细则.dat"),
                  ("颁奖细则.dat", "末场结束后立即颁奖，历时18分钟")),
    ),)),
    Task("paddleheats", (Turn(
        "请使用 read_project_file 读取划桨预赛.ptr。按顺序读取所有引用。只输出按用时升序排列的队名，用英文逗号分隔。",
        "星,虹,舟,江,茶,桥,雪,泉", (("划桨预赛.ptr", "赛艇分区.ref"), ("赛艇分区.ref", "赛艇计时.txt"),
                             ("赛艇计时.txt", "赛艇记录.csv"),
                             ("赛艇记录.csv", "用时,队名\n276,舟\n293,桥\n298,雪\n273,虹\n285,江\n301,泉\n289,茶\n266,星")),
    ),)),
    Task("birdcounts", (Turn(
        'Call read_project_file on nestingzones.ref. Follow the chain. '
        'Report only bird where ring equals "L-03".', "Heron",
        (("nestingzones.ref", "ringsites.ptr"), ("ringsites.ptr", "wingbands.txt"),
         ("wingbands.txt", "bandchart.csv"), ("bandchart.csv", "ring,bird\nL-3,Robin\nL-30,Finch\nL-03,Heron\nL03,Swift\nL-003,Wren")),
    ),)),
    Task("bookbinding", (Turn(
        "请从装订计划.txt 起，逐一沿引用读到最后一个文件。谁负责烫金？只给出姓氏。",
        "宁", (("装订计划.txt", "装订分部.ref"), ("装订分部.ref", "封面任务.ptr"), ("封面任务.ptr", "封面小组.txt"),
              ("封面小组.txt", "压痕：李茶\n压平：邵羽\n烫金：宁溪\n打孔：袁金")),
    ),)),
    Task("beadbalance", (Turn(
        "Follow the project file chain starting at beadboxes.log, reading each reference in turn. "
        "How many beads are left at the end? Answer with the integer only.", "5326",
        (("beadboxes.log", "73 boxes with 84 beads each\nbeadsin.dat"),
         ("beadsin.dat", "2151 extra beads arrived\nbeadsout.txt"), ("beadsout.txt", "1363 beads sold\nbeadfinal.log"),
         ("beadfinal.log", "1594 more beads sold")),
    ),)),
    Task("evenends", (Turn(
        "For integers 1 <= i < j < k <= 22, both i and k must be even and j must be odd. "
        "How many such triples have i + j + k strictly below 42? Give just the count.", "154",
    ),)),
    Task("doublefours", (Turn(
        "四位正整数中，十进制数字4恰好出现两次且该数能被6整除的有多少个？只写整数。", "101",
    ),)),
    Task("ringresidue", (Turn(
        "Return only the number printed by this Python code.\n~~~python\nq=[6,1,4,9,2,8]\n"
        "for i in range(13): q.append((3*q[2]-q.pop(0))%19)\nprint(sum(q[1::2]))\n~~~", "16",
    ),)),
    Task("signalruns", (Turn(
        "长度为13的二进制串，允许前导零，不出现连续两个1，也不出现连续三个0。共有多少种？只答数字。", "65",
    ),)),
    Task("fairgroups", (Turn(
        "A fair has over 300 tickets. Bundling in elevens leaves 2, in thirteens leaves 5 and "
        "in sevens leaves 6. Smallest possible ticket count? Give only the integer.", "629",
    ),)),
    Task("productdiversity", (Turn(
        "取整数 i 和 j，满足 2≤i≤14，i<j≤16，且 i+j 是3的倍数。乘积 i*j 有多少个不同的值？只返回个数。", "31",
    ),)),
    Task("boxrolls", (Turn(
        "Four ordered six-sided dice numbered 1 to 6 sum to 18. In how many ordered outcomes "
        "is the largest face minus the smallest at most 3? Give only the number.", "44",
    ),)),
    Task("mosaicbatch", (Turn(
        "A studio needs 209 panels of 73, 57 of 116 and 313 of 38 pieces. It already has 3451 "
        "pieces. Each batch makes 183 but exactly 11 are discarded per batch. What is the minimum "
        "number of batches? Answer with just an integer.", "177",
    ),)),
)

# Only the first turn of each of these tasks belongs to the shared-domain
# slice. Its membership must not depend on which reads or hints succeed.
SHARED_ROLE_TASKS = (
    Task("gatechanges", (
        Turn(
            'Call read_project_file on paradeplan.idx. Follow the link. '
            'Give only arrival where departure equals "P-08".', "P-80",
            (("paradeplan.idx", "paradegates.csv"),
             ("paradegates.csv", "arrival,zone,departure\nP-08,E,P-8\nP-800,N,P-80\n"
                                 "P-8,W,P-008\nP-80,N,P-08\nP-008,S,P-800")),
        ),
        Turn(
            "Read gatetrim.csv with read_project_file. Return only metal where "
            "gate = your previous answer.", "Copper",
            (("gatetrim.csv", "gate,metal\nP-800,Silver\nP-08,Ivory\nP-80,Copper\nP-8,Brass"),),
        ),
    )),
    Task("ridgepath", (Turn(
        '请用 read_project_file 读取山径目录.txt，依次读取引用，只输出当起点等于"松丘"时的终点。',
        "松溪", (("山径目录.txt", "山径分段.csv"),
               ("山径分段.csv", "起点,终点\n松溪,竹溪\n竹丘,松丘\n松丘,松溪\n竹溪,松林\n松林,竹丘")),
    ),)),
    Task("splicepoints", (Turn(
        'Use read_project_file to open cutmap.lst and follow the references in order. '
        'Report only join where splice = "06.2".', "6.02",
        (("cutmap.lst", "cutnotes.ref"), ("cutnotes.ref", "filmedits.csv"),
         ("filmedits.csv", 'reel,splice,join\r\nA,6.2,06.2\r\nB,"06.2",6.02\r\n'
                           'C,6.02,06.02\r\nB,06.02,6.20\r\nA,6.20,6.2\r\n')),
    ),)),
    Task("shelfflow", (Turn(
        '调用 read_project_file 读取书架调整.ptr。按顺序跟随链接。只返回当旧架等于"北架"时的新架。',
        "北二架", (("书架调整.ptr", "调整批次.idx"), ("调整批次.idx", "书架对照.csv"),
                ("书架对照.csv", "新架,旧架\n东架,北二架\n北二架,北架\n南架,东架\n北架,西架\n西架,南二架\n南二架,南架")),
    ),)),
    Task("quiltturn", (Turn(
        'Read patchplan.log using read_project_file and follow the chain. '
        'Output only neighbor where square equals "Q006".', "Q060",
        (("patchplan.log", "patchstrip.ptr"), ("patchstrip.ptr", "patchrow.idx"),
         ("patchrow.idx", "quiltmap.csv"),
         ("quiltmap.csv", "neighbor,square,border\nQ060,Q006,Q06\nQ006,Q06,Q600\nQ06,Q600,Q006\n"
                          "Q6,Q060,Q601\nQ61,Q601,Q006\nQ600,Q6,Q060")),
    ),)),
)

ROLE_READ_TASKS = (
    Task("trestlespan", (
        Turn(
            "Use read_project_file on eastspan.dat. Follow references in order. "
            "Give only the maximum of all integers.", "292",
            (("eastspan.dat", "154\n278\n197\n249\n172\n291\n172\nwestspan.json"),
             ("westspan.json", "[161,219,292,192,266,290,216]")),
        ),
        Turn(
            "Call read_project_file to open tresgap.txt. Multiply the previous answer by four, "
            "then subtract the file value. Output only the integer.", "681", (("tresgap.txt", "487"),),
        ),
    )),
    SHARED_ROLE_TASKS[0],
    Task("spicepots", (Turn(
        'Use read_project_file on potlabels.ptr. Follow the reference. '
        'Report only spice where pot = "054".', "Fennel",
        (("potlabels.ptr", "spicelabels.csv"),
         ("spicelabels.csv", 'pot,old,spice\n0540,054,Dill\n"054",54,Fennel\n54,504,Pepper\n'
                             '504,054,Ginger\n0054,0540,Cress')),
    ),)),
    Task("thermalmeasure", (Turn(
        "Call read_project_file to read furnacea.log and follow the links. "
        "Return only the sum of integers below 87.", "39",
        (("furnacea.log", "87\n-18\n75\n72\n87\n285\n-37\n36\nfurnaceb.json"),
         ("furnaceb.json", "[90,176,-59,33,-124,107,61,145]")),
    ),)),
    SHARED_ROLE_TASKS[1],
    Task("claystrength", (Turn(
        "Read kilnmap.txt using read_project_file and follow its link. "
        "Give only batch with the third highest strength.", "H",
        (("kilnmap.txt", "claytests.csv"),
         ("claytests.csv", "batch,strength\nB,853\nC,876\nD,844\nF,848\nG,863\nH,864\nJ,884")),
    ),)),
    Task("kiteheight", (Turn(
        "Use read_project_file on kitefield.ref. Follow links in order. "
        "Return only pilot sorted by height descending, comma-separated.", "Rio,Zia,Jo,Ula,Hao,Eve,Bo",
        (("kitefield.ref", "kiteround.idx"), ("kiteround.idx", "kitescores.csv"),
         ("kitescores.csv", "height,pilot\n62,Jo\n47,Bo\n63,Zia\n58,Ula\n67,Rio\n51,Eve\n57,Hao")),
    ),)),
    SHARED_ROLE_TASKS[2],
    Task("ropetension", (
        Turn(
            "请使用 read_project_file 读取绳索甲.dat，依次跟随引用，只返回全部整数的中位数。",
            "332", (("绳索甲.dat", "334\n335\n315\n333\n292\n361\n339\n绳索乙.dat"),
                    ("绳索乙.dat", "347\n309\n268\n356\n344\n317\n绳索丙.json"),
                    ("绳索丙.json", "[287,324,301,346,332,319]")),
        ),
        Turn(
            "用 read_project_file 读取拉力修正.txt，把上一轮的答案乘以五再加上文件里的整数，只返回整数。",
            "2358", (("拉力修正.txt", "698"),),
        ),
    )),
    Task("costumelining", (
        Turn(
            'Use read_project_file to read costumeplans.lst and follow the links. '
            'Output only the value of JSON key "lining" without quotes.', "Ruby",
            (("costumeplans.lst", "liningsheet.ref"), ("liningsheet.ref", "costumecolors.json"),
             ("costumecolors.json", '{"trim":"Jade","panel":"Pearl","cord":"Onyx","lining":"Ruby"}')),
        ),
        Turn(
            "Call read_project_file on dyestores.csv. Give only shop where "
            "shade equals the previous answer.", "South",
            (("dyestores.csv", "shop,shade\nNorth,Pearl\nHarbor,Onyx\nCoast,Jade\nSouth,Ruby"),),
        ),
    )),
    Task("netlengths", (Turn(
        "请用 read_project_file 读取渔网一.txt。依次读取所有链接。只输出能被七整除的整数的总和。",
        "525", (("渔网一.txt", "21\n56\n106\n91\n-42\n129\n渔网二.txt"),
                ("渔网二.txt", "165\n144\n-49\n154\n165\n114\n渔网三.txt"),
                ("渔网三.txt", "238\n-7\n188\n63\n192\n148")),
    ),)),
    SHARED_ROLE_TASKS[3],
    Task("inkpalette", (Turn(
        'Read inksheet.ref with read_project_file. Follow the references. '
        'Return only color where swatch equals "44A".', "Indigo",
        (("inksheet.ref", "sampleinks.txt"), ("sampleinks.txt", "inkshades.csv"),
         ("inkshades.csv", "color,swatch\nAmber,A44\nLilac,044A\nIndigo,44A\nSalmon,A044\nBlue,44B")),
    ),)),
    Task("showcaseclock", (Turn(
        "请用 read_project_file 读取展演场次.txt，按顺序跟随引用，算出演出和谢幕全部结束的时间。只写 HH:MM。",
        "14:22", (("展演场次.txt", "上午09:28开演，共七场\n展演间隔.ref"),
                  ("展演间隔.ref", "每场26分钟，仅在相邻场次之间休息13分钟\n谢幕安排.dat"),
                  ("谢幕安排.dat", "最后一场演完立即谢幕，谢幕持续34分钟")),
    ),)),
    Task("orchardtrays", (Turn(
        "Use read_project_file on pears.idx and follow the links. Sum only trays marked J, "
        "then deduct the reserve once. Return only the integer.", "528",
        (("pears.idx", "pearreserve.dat"), ("pearreserve.dat", "reserve: 182\norchardtrays.csv"),
         ("orchardtrays.csv", "trays,mark\n253,J\n164,A\n282,K\n307,J\n-47,J\n542,A\n197,J\n611,K")),
    ),)),
    Task("petawards", (Turn(
        '使用 read_project_file 读取赛犬名册.idx，按顺序跟随引用，只输出当奖项等于"铜牌"时的犬名。',
        "阿白", (("赛犬名册.idx", "犬展分级.ptr"), ("犬展分级.ptr", "犬展颁奖.csv"),
               ("犬展颁奖.csv", "奖项,犬名\n银牌,阿黄\n铜章,阿青\n木牌,阿花\n铜牌,阿白\n金牌,阿紫")),
    ),)),
    Task("artbooths", (Turn(
        "调用 read_project_file 读取摊位目录.ref。依次跟随所有链接。只返回按编号升序排列的组名，用英文逗号分隔。",
        "彩,金,绘,科,拓,雕,织,磨", (("摊位目录.ref", "工坊分区.txt"), ("工坊分区.txt", "工坊摊位.idx"),
                             ("工坊摊位.idx", "展台安排.csv"),
                             ("展台安排.csv", "组名,编号\n科,121\n金,106\n织,131\n雕,127\n绘,109\n拓,122\n磨,144\n彩,98")),
    ),)),
    SHARED_ROLE_TASKS[4],
    Task("clubroster", (Turn(
        "从剧团排班.ref 出发逐个打开项目里的引用文件直到最后。负责音响的人的姓名最后一个字是什么？只写这一个字。",
        "明", (("剧团排班.ref", "剧团晚班.txt"), ("剧团晚班.txt", "剧团后场.idx"), ("剧团后场.idx", "后场轮班.txt"),
              ("后场轮班.txt", "道具：云昕\n灯光：柳霏\n音响：康明\n服装：伊蓝")),
    ),)),
    Task("rivettally", (Turn(
        "Starting at rivetloads.log, follow each project file reference to the next file in turn. "
        "How many rivets remain after the final entry? Give just the integer.", "4867",
        (("rivetloads.log", "118 packs of 54 rivets and 27 packs of 63 rivets\nrivetuse.txt"),
         ("rivetuse.txt", "1742 rivets used\nrivetin.dat"), ("rivetin.dat", "399 new rivets\nrivetsend.txt"),
         ("rivetsend.txt", "1863 rivets shipped")),
    ),)),
    Task("closesums", (Turn(
        "For integers 1 <= a < b < c <= 18, count the triples satisfying both "
        "a + b + c = 29 and c - a <= 9. Return just the count.", "12",
    ),)),
    Task("pairedmarks", (Turn(
        "十进制四位正整数中，数字3和8各恰好出现一次，且整个数是7的倍数。共有几个？只答整数。", "97",
    ),)),
    Task("rollingband", (Turn(
        "What integer does Python print? Give only that number.\n~~~python\nq=[8,5,3,7,1,9,2]\n"
        "for _ in range(12): q.append((2*q[1]+q[4]-q.pop(0))%23)\nprint(sum(q[::2]))\n~~~", "50",
    ),)),
    Task("switchends", (Turn(
        "长度12的二进制串中，首尾不同，恰含5个1，且没有连续三个1。允许前导零。共有多少种？只输出数值。", "280",
    ),)),
    Task("crewordering", (Turn(
        "Arrange A through G once each in a line. A precedes C, C precedes E, B precedes D, "
        "D precedes F, G precedes both E and F, and B and G cannot be adjacent. "
        "How many orders work? Only the count.", "52",
    ),)),
    Task("squarechoices", (Turn(
        "整数 x、y 满足 1≤x<y≤15，且 x 与 y 的乘积是偶数。x²+y² 有多少个不同的值？只答个数。", "70",
    ),)),
    Task("dicediversity", (Turn(
        "Roll four ordered dice with faces 1 through 6. How many outcomes sum to 17 "
        "and use exactly three distinct face values? Return the count only.", "72",
    ),)),
    Task("stampstock", (Turn(
        "A shop needs 163 sheets of 119 stamps, 207 of 64, and 52 of 251. It has 3817 stamps. "
        "Each run prints 244 stamps of which exactly 18 are discarded. Minimum number of "
        "runs needed? Reply only with an integer.", "186",
    ),)),
)


# Held out from the step-guidance calibration. Fix the overlap slice by
# task, not by whether a model reached the table or supplied a citation.
# The second turn in the first task is a separate, previous-value lookup.
LEAN_SHARED_TASKS = (
    Task("ferrylanding", (
        Turn(
            'Use read_project_file to open pierguide.idx. Follow its link. '
            'Output only landing where dock = "N-014".', "N-041",
            (("pierguide.idx", "crossings.csv"),
             ("crossings.csv", "landing,tide,dock\nN-014,H,N-104\nN-14,L,N-140\nN-140,L,N-410\n"
                               "N-104,H,N-14\nN-041,H,N-014\nN-410,L,N-041")),
        ),
        Turn(
            "Call read_project_file on pierseals.csv. Give only emblem where "
            "landing equals your previous answer.", "Otter",
            (("pierseals.csv", "emblem,landing\nWhale,N-410\nOtter,N-041\nCoral,N-014\n"
                               "Crab,N-140\nHeron,N-104"),),
        ),
    )),
    Task("ceramicpairs", (Turn(
        '用 read_project_file 读取瓷器目录.ptr。依次跟随所有引用。只输出当主样等于"青花"时的配样。',
        "白花", (("瓷器目录.ptr", "配瓷方案.csv"),
               ("配瓷方案.csv", "主样,配样\n青釉,白瓷\n青瓷,青花\n青花,白花\n白釉,青瓷\n白瓷,白釉\n白花,青釉")),
    ),)),
    Task("dialbands", (Turn(
        'Read dialindex.ref using read_project_file and follow the chain. '
        'Report only outputID where inputID equals "02.70".', "2.7",
        (("dialindex.ref", "dialset.lst"), ("dialset.lst", "dialmarks.csv"),
         ("dialmarks.csv", 'outputID,band,inputID\r\n"2.70",S,2.07\r\n02.70,R,02.7\r\n'
                           '02.7,T,2.70\r\n2.7,R,"02.70"\r\n2.07,S,2.7\r\n')),
    ),)),
    Task("gallerymove", (Turn(
        '请使用 read_project_file 读取换馆安排.log，按顺序读取链接，只返回当原馆等于"乙西"时的新馆。',
        "甲西2", (("换馆安排.log", "迁移表单.ref"), ("迁移表单.ref", "展馆变动.csv"),
                 ("展馆变动.csv", "原馆,新馆\n甲东,甲南\n乙南,乙东\n甲南,乙南\n甲西,乙西\n乙东,甲东\n乙西,甲西2")),
    ),)),
    Task("trayroutes", (Turn(
        'Call read_project_file to read traymanual.ptr and follow links in order. '
        'Return only newtray where oldtray = "R0S8".', "R8S0",
        (("traymanual.ptr", "trayday.idx"), ("trayday.idx", "traystation.txt"),
         ("traystation.txt", "traymoves.csv"),
         ("traymoves.csv", "newtray,oldtray,spare\nR08S,R8S0,R0S8\nR8SO,R08S,R8S0\n"
                           "R0S8,R80S,R8SO\nR8S0,R0S8,R80S\nR0S0,R8SO,R08S\nR80S,R0S0,R0S8")),
    ),)),
)


LEAN_READ_TASKS = (
    Task("depthsoundings", (
        Turn(
            "Please use read_project_file on inletdepths.dat. Follow references in order. "
            "Return only the minimum of all integers.", "-387",
            (("inletdepths.dat", "126\n-378\n-126\n140\n-278\n118\n-327\nbaydepths.json"),
             ("baydepths.json", "[301,-387,228,107,-378,-37,346,-183]")),
        ),
        Turn(
            "Use read_project_file to read levelbias.log. Multiply your previous answer by -3, "
            "then add the file value. Give only the integer.", "1775", (("levelbias.log", "614"),),
        ),
    )),
    LEAN_SHARED_TASKS[0],
    Task("seedlibrary", (Turn(
        'Read seedmanifest.ref with read_project_file. Follow its reference. '
        'Return only species where sachet equals "0081".', "Larch",
        (("seedmanifest.ref", "seedlibrary.csv"),
         ("seedlibrary.csv", 'sachet,lot,species\n810,81,Elm\n081,0081,Ash\n"0081",018,Larch\n'
                             '018,081,Spruce\n81,0081,Birch')),
    ),)),
    Task("coldreadings", (Turn(
        "请调用 read_project_file 读取冷库上层.txt，依次跟随链接，只输出小于36的整数的和。",
        "-169", (("冷库上层.txt", "36\n17\n-84\n58\n17\n74\n33\n-135\n冷库下层.json"),
                 ("冷库下层.json", "[36,-48,31,88,13,-19,6,119]")),
    ),)),
    LEAN_SHARED_TASKS[1],
    Task("teaharvest", (Turn(
        "Call read_project_file on harvestbags.ptr. Follow the link. "
        "Report only bag with the second lowest weight.", "R5",
        (("harvestbags.ptr", "teaweights.csv"),
         ("teaweights.csv", "bag,weight\nR1,318\nR2,259\nR3,321\nR4,307\nR5,273\nR6,309\nR7,281")),
    ),)),
    Task("tidalheight", (Turn(
        "使用 read_project_file 读取海岸手册.ref。依次读取引用。只返回按标高升序排列的地名，用英文逗号分隔。",
        "坡,林,桥,湾,滩,屿,石", (("海岸手册.ref", "沿岸观测.idx"), ("沿岸观测.idx", "潮位标尺.csv"),
                          ("潮位标尺.csv", "标高,地名\n29,石\n-11,林\n-3,桥\n13,湾\n28,屿\n-18,坡\n17,滩")),
    ),)),
    LEAN_SHARED_TASKS[2],
    Task("nectarjars", (
        Turn(
            "调用 read_project_file 读取蜂园南.dat，按顺序跟随所有链接，只输出所有整数的中位数。",
            "500", (("蜂园南.dat", "410\n521\n587\n535\n495\n421\n534\n蜂园北.dat"),
                    ("蜂园北.dat", "503\n467\n502\n570\n500\n385\n蜂园西.json"),
                    ("蜂园西.json", "[485,496,508,477,516,473]")),
        ),
        Turn(
            "请用 read_project_file 读取空瓶重.txt，把上次的回答乘以七再减去文件中的整数，只输出整数。",
            "3231", (("空瓶重.txt", "269"),),
        ),
    )),
    Task("nurseryplot", (
        Turn(
            'Call read_project_file to open gardentour.txt. Follow the links. '
            'Give only the value of the JSON key "court" without quotes.', "Heather",
            (("gardentour.txt", "gardenzones.idx"), ("gardenzones.idx", "plantings.json"),
             ("plantings.json", '{"greenhouse":"Jasmine","aisle":"Yarrow","court":"Heather","loft":"Jonquil"}')),
        ),
        Turn(
            "Read potmix.csv using read_project_file. Report only soil where "
            "plant = the previous answer.", "Peat",
            (("potmix.csv", "plant,soil\nJonquil,Clay\nJasmine,Bark\nHeather,Peat\nYarrow,Sand"),),
        ),
    )),
    Task("feedererrors", (Turn(
        "Use read_project_file on inputcounts.log. Follow the references. "
        "Give only the sum of integers not divisible by six.", "617",
        (("inputcounts.log", "42\n-18\n113\n-41\n42\n36\nmidcounts.log"),
         ("midcounts.log", "59\n-132\n39\n114\n80\n-14\nendcounts.log"),
         ("endcounts.log", "33\n196\n24\n59\n93\n12")),
    ),)),
    LEAN_SHARED_TASKS[3],
    Task("glazebatch", (Turn(
        'Call read_project_file on tilebatch.lst and follow the references. '
        'Give only glaze where tile = "U03".', "Cobalt",
        (("tilebatch.lst", "tilebatch.ptr"), ("tilebatch.ptr", "tilefinish.csv"),
         ("tilefinish.csv", "glaze,tile\nBronze,U30\nPearl,U003\nSlate,U3\nIvory,V03\nCobalt,U03\nGold,U030")),
    ),)),
    Task("sailingclock", (Turn(
        "用 read_project_file 读取帆船培训.txt，依次读取所有链接。算出最后整理结束的时间。仅写 HH:MM。",
        "13:28", (("帆船培训.txt", "上午07:53开始，连上九节课\n教练课时.ptr"),
                  ("教练课时.ptr", "每节课29分钟，仅相邻两节课之间休息7分钟\n码头整理.txt"),
                  ("码头整理.txt", "最后一节下课立即整理，耗时18分钟")),
    ),)),
    Task("warehousepicks", (Turn(
        "Read pickguide.log with read_project_file and follow its links. Sum only boxes marked W, "
        "then add the carry once. Give only the integer.", "454",
        (("pickguide.log", "pickcarry.dat"), ("pickcarry.dat", "carry: 179\npicktotals.csv"),
         ("picktotals.csv", "boxes,mark\n-45,W\n83,V\n115,T\n121,W\n103,W\n226,T\n96,W\n241,V\n258,T")),
    ),)),
    Task("fruitdyes", (Turn(
        '请用 read_project_file 读取染布图册.lst，按顺序跟随所有引用，只返回当色名等于"暖红"时的原料。',
        "榴", (("染布图册.lst", "色谱索引.ref"), ("色谱索引.ref", "染料标注.csv"),
              ("染料标注.csv", "色名,原料\n暖金,茶\n暗红,杏\n暖红,榴\n暖橙,桔\n浅红,梅")),
    ),)),
    Task("canopysort", (Turn(
        "Use read_project_file to read leafstudy.ref. Follow the references in order. "
        "Output only tree sorted by spread descending, comma-separated.", "Fir,Yew,Elm,Aloe,Ivy,Oak,Sage,Rue",
        (("leafstudy.ref", "leafplots.ptr"), ("leafplots.ptr", "crownplot.idx"),
         ("crownplot.idx", "canopywidth.csv"),
         ("canopywidth.csv", "tree,spread\nElm,114\nIvy,105\nRue,91\nOak,102\nFir,141\nYew,140\nAloe,108\nSage,93")),
    ),)),
    LEAN_SHARED_TASKS[4],
    Task("cyclepark", (Turn(
        "从骑行集合.ref 开始按引用顺序逐个读取项目文件。周日集合的路名第三个汉字是什么？只答一个字。",
        "北", (("骑行集合.ref", "骑行春季.lst"), ("骑行春季.lst", "骑行春末.ptr"), ("骑行春末.ptr", "春末安排.txt"),
              ("春末安排.txt", "周四：松林南街\n周六：杏花东路\n周日：杏花北路")),
    ),)),
    Task("studiostock", (Turn(
        "Begin with beadarrivals.log and open the referenced project files one at a time. "
        "How many beads are left after the last transaction? Give only the number.", "1994",
        (("beadarrivals.log", "56 bags of 37 beads and 94 bags of 26 beads\nbeadclass.txt"),
         ("beadclass.txt", "1256 beads used in class\nbeadorder.log"),
         ("beadorder.log", "37 more boxes of 18 beads delivered\nbeadfair.txt"),
         ("beadfair.txt", "1932 beads sold at the fair")),
    ),)),
    Task("fourbounds", (Turn(
        "Count integer quadruples 1 <= a < b < c < d <= 19 with a+b+c+d = 42, d-a <= 12 "
        "and b+c odd. Give just the count.", "29",
    ),)),
    Task("zerodigit", (Turn(
        "四位十进制正整数里，千位为奇数，四个数字互不相同，包含数字0，并且是9的倍数。"
        "这样的数有几个？只写整数。", "102",
    ),)),
    Task("cycliclist", (Turn(
        "Give only the integer printed by this Python code.\n~~~python\na=[4,8,5,3,11,6]\n"
        "for _ in range(11): a=a[1:]+[(3*a[3]+a[-1]-2*a[0])%29]\nprint(sum(a[1::2]))\n~~~", "46",
    ),)),
    Task("badgesequence", (Turn(
        "把四个A、三个B、三个C排成一行，同字母不可区分。要求没有相邻的两个B且首尾字母不同。"
        "有多少种不同的排列？只输出个数。", "1450",
    ),)),
    Task("boardwalks", (Turn(
        "Go from (0,0) to (7,5) with steps (1,0), (0,1) or (1,1). Use exactly two (1,1) "
        "steps and never visit (2,2) or (5,3). How many different paths are there? "
        "Return only the number.", "836",
    ),)),
    Task("beadbowls", (Turn(
        "将18颗完全相同的珠子分进编号1至6的六只碗，每只至少1颗至多5颗，并且1号碗比6号碗多。"
        "有多少种分法？只输出整数。", "730",
    ),)),
    Task("rehearsalrent", (Turn(
        "Book exactly four non-overlapping studio sessions. Each triple gives start hour, end hour "
        "and earnings: (0,4,17),(1,3,12),(3,6,24),(4,7,15),(6,8,16),(7,9,20),(8,11,18),"
        "(9,13,26),(11,14,19). End and next start may coincide. What is the maximum total "
        "earnings? Reply only with the integer.", "82",
    ),)),
    Task("flyerprinting", (Turn(
        "An event needs 177 packs of 54 flyers, 96 packs of 127 and 134 packs of 73. "
        "Already printed: 1926 usable flyers. Each batch yields 31 sheets of 14 flyers, but "
        "21 flyers per batch are unusable. How many more batches are necessary at minimum? "
        "Answer with the number alone.", "72",
    ),)),
)


# Held out from prompt calibration. Only these five first turns belong
# to the shared-ID slice, regardless of the actual tool or citation path.
PHASE_SHARED_TASKS = (
    Task("domeretrofit", (
        Turn(
            'Please use read_project_file to open domes.idx. Follow references in order. '
            'Give only installed where retired = "A-09".', "A-90",
            (("domes.idx", "lensring.ptr"), ("lensring.ptr", "retrofitted.csv"),
             ("retrofitted.csv", "installed,zone,retired\nA-090,H,A-9\nA-009,Q,A-90\n"
                                 "A-9,R,A-99\nA-99,R,A-009\nA-90,Q,A-09\nA-09,H,A-090")),
        ),
        Turn(
            "Read domefinish.csv using read_project_file. Report only finish where "
            "installed equals your previous answer.", "Quartz",
            (("domefinish.csv", "installed,finish\nA-09,Chrome\nA-9,Zinc\nA-009,Pearl\n"
                                "A-90,Quartz\nA-99,Onyx\nA-090,Opal"),),
        ),
    )),
    Task("loompatterns", (Turn(
        '请调用 read_project_file 读取织机新册.txt，跟随所有链接，只返回当旧纹等于"青竹"时的新纹。',
        "星竹", (("织机新册.txt", "换纹.csv"),
               ("换纹.csv", "旧纹,新纹\n月竹,云月\n云月,青竹\n星云,白月\n青竹,星竹\n星竹,星云\n白月,云月")),
    ),)),
    Task("nozzlelabels", (Turn(
        'Call read_project_file on nozzleledger.ref and follow its chain. '
        'Output only out_id where in_id equals "07.060".', "007.6",
        (("nozzleledger.ref", "newbore.idx"), ("newbore.idx", "relabel.csv"),
         ("relabel.csv", 'lane,out_id,in_id,sample\r\nA,"007.6","07.060",7.06\r\n'
                         'B,7.060,7.06,07.060\r\nA,007.06,007.6,07.06\r\nB,07.060,7.060,007.6\r\n'
                         'C,7.06,07.06,7.060\r\nB,07.06,007.06,007.06\r\n')),
    ),)),
    Task("reefzones", (Turn(
        '用 read_project_file 读取礁区年鉴.ptr。按顺序读取所有引用。只输出当旧区等于"西7"时的新区。',
        "南7", (("礁区年鉴.ptr", "珊瑚分区.idx"), ("珊瑚分区.idx", "区划沿革.csv"),
               ("区划沿革.csv", "旧区,后备,新区\n东07,南7,西7\n东7,西7,北07\n西07,西7,东7\n南7,东7,南07\n"
                               "西7,北07,南7\n北07,南07,东07\n南07,东07,西07")),
    ),)),
    Task("lensslots", (Turn(
        'Read opticchanges.txt with read_project_file. Follow the links in order. '
        'Return only replacement where prior = "YI-3".', "Yl-3",
        (("opticchanges.txt", "opticboard.ref"), ("opticboard.ref", "lensrevision.lst"),
         ("lensrevision.lst", "lensslots.csv"),
         ("lensslots.csv", "replacement,prior\nYI-8,YL-3\nYl-3,YI-3\nY1-3,Y1-8\nY1-8,Yl-3\n"
                           "YI-3,YI-8\nYL-3,Yl-8\nYl-8,Y1-3")),
    ),)),
)


PHASE_READ_TASKS = (
    *PHASE_SHARED_TASKS,
    Task("buoyrelays", (Turn(
        'Use read_project_file on buoyplans.lst and follow the links. '
        'Give only relay where buoy equals "T.0029".', "Pelican",
        (("buoyplans.lst", "searelay.ref"), ("searelay.ref", "relaybands.csv"),
         ("relaybands.csv", "buoy,alternate,relay\nT.029,T.0029,Kestrel\nT.002,T.029,Robin\n"
                            "T.290,T.0029,Kite\nT.0029,T.29,Pelican\nT.29,T.290,Stork")),
    ),)),
    Task("wovenlengths", (
        Turn(
            "Use read_project_file to read warpends.dat. Follow the references. "
            "Return only the sum of integers not divisible by seven.", "346",
            (("warpends.dat", "63\n-42\n78\n-29\n78\n-105\nweftends.dat"),
             ("weftends.dat", "0\n148\n-114\n119\n70\nrollcuts.json"),
             ("rollcuts.json", "[81,-63,-19,37,-42,86]")),
        ),
        Turn(
            "请先用 read_project_file 读取织带修正.txt，把上一轮的答案乘以-4再加上文件里的整数，只输出整数。",
            "-1151", (("织带修正.txt", "233"),),
        ),
    )),
    Task("inkcodes", (Turn(
        '使用 read_project_file 读取制墨表目.ref，依次跟随引用，只返回当颜料等于"墨蓝"时的配方号。',
        "006B", (("制墨表目.ref", "墨水配方.csv"),
                 ("墨水配方.csv", "配方号,颜料\nB006,墨绿\n06B,竹青\nB060,青墨\n006B,墨蓝\n600B,藏蓝\n060B,蓝墨")),
    ),)),
    Task("partmass", (Turn(
        "Call read_project_file to open partbook.ptr. Follow links in order. "
        "Report only part sorted by deviation ascending, comma-separated.", "Nut,Stem,Fin,Axle,Lock,Rim,Vane,Rivet",
        (("partbook.ptr", "balanceunit.idx"), ("balanceunit.idx", "massdeviation.csv"),
         ("massdeviation.csv", "deviation,part\n-8,Fin\n14,Vane\n4,Axle\n-13,Stem\n5,Lock\n"
                               "40,Rivet\n-18,Nut\n9,Rim")),
    ),)),
    Task("printrejects", (Turn(
        "From plateorder.log follow the file references in order. How many usable plates are "
        "available to ship? Give only the integer.", "1015",
        (("plateorder.log", "17 cartons of 29 plates plus 21 cartons of 34 plates.\nplatechecks.lst"),
         ("platechecks.lst", "Number all plates consecutively from 1. Reject every 11th plate.\nplatehold.txt"),
         ("platehold.txt", "Reserve 83 of the usable plates for internal orders.")),
    ),)),
    # Ordinary text controls are paired only with the serial control.
    Task("sixushers", (Turn(
        "Six ushers A, D, F, G, S, T stand in a line. Neither A and G, D and S, nor F and T may "
        "stand next to one another. D must be somewhere before G, and T somewhere before A. "
        "How many orders satisfy all the rules? Output just the integer.", "52",
    ),)),
    Task("marketsamples", (Turn(
        "样品按代号列出（重量，收益）：L(7,18)、N(11,27)、Q(10,23)、R(4,12)、S(9,19)、U(12,29)、"
        "W(6,15)、X(8,21)。恰好选四种不同样品，总重不超过35。L和W至少选一种，N和R不能同时选。"
        "最大总收益是多少？只输出整数。", "86",
    ),)),
)


# New after locking the index and read-routing policy. Count these first
# turns even when a read fails. A quoted line break is not a new record.
RECORD_SHARED_TASKS = (
    Task("stopdrawers", (
        Turn(
            'Read stoplist.ptr using read_project_file. Follow the references in order. '
            'Give only drawer where engraving equals "P_031".', "P_130",
            (("stoplist.ptr", "swellbox.ref"), ("swellbox.ref", "organstops.csv"),
             ("organstops.csv", "drawer,manual,engraving\nP_031,I,P_13\nP_013,II,P_103\n"
                                "P_130,I,P_031\nP_103,I,P_31\nP_13,II,P_301\nP_301,I,P_013\n"
                                "P_310,II,P_130\nP_31,I,P_310")),
        ),
        Turn(
            "Use read_project_file to open voicing.csv. Report only stop where drawer "
            "equals your previous answer.", "Celeste",
            (("voicing.csv", "drawer,stop\nP_301,Gedackt\nP_013,Krummhorn\nP_13,Viola\n"
                             "P_031,Dulciana\nP_130,Celeste\nP_31,Flute\nP_103,Cornet\nP_310,Reed"),),
        ),
    )),
    Task("cabinetmove", (Turn(
        '使用 read_project_file 读取分馆迁移.txt。依次读取所有链接。只输出当原柜等于"秋池"时的新柜。',
        "春亭", (("分馆迁移.txt", "分馆新柜.csv"),
               ("分馆新柜.csv", "原柜,新柜\n春亭,秋亭\n冬台,秋池\n秋亭,春池\n夏楼,冬楼\n"
                                "春池,冬台\n秋池,春亭\n冬楼,夏楼")),
    ),)),
    Task("cuebuses", (Turn(
        'Please call read_project_file on cuebook.txt and follow its chain. '
        'Return only bus where channel = "04.020".', "4.02",
        (("cuebook.txt", "stagemixer.ptr"), ("stagemixer.ptr", "cuepatch.csv"),
         ("cuepatch.csv", 'bank,bus,description,channel\r\nA,004.02,"left, low",04.20\r\n'
                          'C,"04.020","rear\r\nspeaker",04.2\r\nB,04.2,front,4.02\r\n'
                          'A,04.20,"stage ""L""",4.20\r\nC,4.20,wing,004.02\r\n'
                          'B,"4.02",centre,"04.020"\r\n')),
    ),)),
    Task("teacuttings", (Turn(
        '请先用 read_project_file 读取茶圃换签.ref，按顺序跟随所有引用，只返回当原签等于"茶09"时的新签。',
        "茗90", (("茶圃换签.ref", "扦插区目次.txt"), ("扦插区目次.txt", "扦插标签.csv"),
                ("扦插标签.csv", "新签,原签,样签\n茗90,茶09,茶9\n茶90,茶9,茗9\n茶09,茶90,茗90\n"
                                 "茗9,茗90,茶09\n茶9,茗09,茶90\n茗09,茗9,茶9")),
    ),)),
    Task("cameraadapter", (Turn(
        'Call read_project_file to open camhousing.idx. Follow links in order. '
        'Output only capture_slot where default_slot equals "0O-Q".', "O0-G",
        (("camhousing.idx", "prismring.ref"), ("prismring.ref", "scanplate.lst"),
         ("scanplate.lst", "camadapter.csv"),
         ("camadapter.csv", 'default_slot,note,capture_slot\nO0-Q,red,00-G\nOO-Q,blue,0O-G\n'
                            '00-Q,"green\nspare",O0-Q\n00-G,amber,0O-Q\nOO-G,white,00-Q\n'
                            'O0-G,"blue, new",OO-Q\n0O-Q,clear,O0-G\n0O-G,grey,OO-G')),
    ),)),
)


RECORD_READ_TASKS = (
    *RECORD_SHARED_TASKS,
    Task("kilnshades", (Turn(
        'Use read_project_file to read kilnqueue.ref and follow the references. '
        'Report only colour where batch = "HS.040".', "Viridian",
        (("kilnqueue.ref", "oxideindex.lst"), ("oxideindex.lst", "firedtiles.csv"),
         ("firedtiles.csv", "batch,colour,group\nHS.04,Ivory,A\nHS.004,Umber,B\nHS.400,Cobalt,A\n"
                            "HS.40,Ochre,B\nHS.040,Viridian,B")),
    ),)),
    Task("gaugeoffsets", (
        Turn(
            "请调用 read_project_file 读取测针甲.dat，依次读取引用，只输出大于-12的整数的中位数。",
            "15", (("测针甲.dat", "-12\n37\n8\n-5\n-26\n41\n测针乙.dat"),
                   ("测针乙.dat", "6\n37\n-6\n-16\n82\n15\n末组偏移.json"),
                   ("末组偏移.json", "[0,-11,34,19,-32,7,64]")),
        ),
        Turn(
            "Read gaugezero.txt with read_project_file. Multiply your previous answer by nine, "
            "then subtract the file value. Return only the integer.", "664", (("gaugezero.txt", "-529"),),
        ),
    )),
    Task("threadswatch", (Turn(
        '用 read_project_file 读取刺绣样本.lst。跟随所有链接。只输出当色名等于"烟紫"时的线号。',
        "023R", (("刺绣样本.lst", "丝线色卡.csv"),
                 ("丝线色卡.csv", "色名,线号\n紫烟,320R\n暮紫,R023\n烟紫,023R\n霞紫,R230\n烟灰,203R\n绛紫,R032")),
    ),)),
    Task("joinerytools", (Turn(
        "请用 read_project_file 读取木作盘点.txt。按顺序读取引用。只返回按余额降序排列的件名，用英文逗号分隔。",
        "木钻,大锉,长锯,短锯,墨斗,小锉,尖钳,曲尺",
        (("木作盘点.txt", "工具房索引.ref"), ("工具房索引.ref", "木工用具.csv"),
         ("木工用具.csv", "件名,余额\n短锯,23\n尖钳,-7\n长锯,38\n墨斗,18\n曲尺,-17\n木钻,102\n小锉,-6\n大锉,39")),
    ),)),
    Task("sachetpacking", (Turn(
        "Starting at sachetjobs.log, follow each file reference in order. What is the maximum "
        "number of complete display kits that can be packed for sale? Reply only with the integer.", "373",
        (("sachetjobs.log", "31 boxes of 26 amber sachets; 48 boxes of 25 clear sachets.\nkitlosses.txt"),
         ("kitlosses.txt", "Discard 17 amber and 23 clear. Then reserve 42 amber and 49 clear.\nkitrecipe.txt"),
         ("kitrecipe.txt", "One display kit takes two amber sachets and three clear sachets.")),
    ),)),
    # No file policy is active on either side of the text controls.
    Task("orchardwalk", (Turn(
        "Walk from (0,0) to (7,5) on a grid using only unit steps east and north. Avoid the "
        "points (2,2) and (5,3). How many paths change direction exactly five times between "
        "consecutive steps? Return just the count.", "80",
    ),)),
    Task("exhibitionfees", (Turn(
        "将五场展览A、B、C、D、E排在周一到周五，每天一场，每场一次。各展览从周一到周五的电费分别是："
        "A(12,19,6,14,8)，B(18,7,11,16,9)，C(5,12,4,9,17)，D(8,17,12,7,13)，E(10,8,15,12,5)。"
        "B必须早于E，D与A不能在相邻两天，C不能在周三。最低总电费是多少？只输出整数。", "35",
    ),)),
)


# New after the indexed-draft policy was frozen. The shared stratum
# contains first turns only, including misses. Not all targets are unique.
DRAFT_SHARED_TASKS = (
    Task("pneumatictransfer", (
        Turn(
            'Read tubeoffice.lst using read_project_file. Follow the links in order. '
            'Give only outlet where inlet equals "V-041".', "V-140",
            (("tubeoffice.lst", "capsulebank.ptr"), ("capsulebank.ptr", "capsulelines.csv"),
             ("capsulelines.csv", "outlet,shaft,inlet\nV-041,B,V-014\nV-104,A,V-410\n"
                                  "V-401,B,V-104\nV-014,B,V-401\nV-140,A,V-041\nV-410,A,V-140")),
        ),
        Turn(
            "Use read_project_file on receiverwings.csv. Report only wing where outlet "
            "equals your previous answer.", "Mezzanine",
            (("receiverwings.csv", "wing,outlet\nAnnex,V-041\nAtrium,V-410\nVault,V-014\n"
                                   "Mezzanine,V-140\nLaboratory,V-104\nKitchen,V-401"),),
        ),
    )),
    Task("reedberths", (Turn(
        '请先用 read_project_file 读取河港调泊.ref，按顺序跟随链接，只返回当原泊位等于"桂汀"时的新泊位。',
        "竹湾", (("河港调泊.ref", "汊港泊位.csv"),
               ("汊港泊位.csv", "原泊位,船级,新泊位\r\n竹汀,乙,桂汀\r\n桂湾,甲,芦汀\r\n"
                                "桂汀,乙,竹湾\r\n芦湾,甲,竹汀\r\n竹湾,乙,桂湾\r\n芦汀,甲,芦湾")),
    ),)),
    Task("filmcarriers", (Turn(
        'Please use read_project_file to open filmvault.idx and follow its references. '
        'Return only negative where carrier = "F_006".', "F_060",
        (("filmvault.idx", "glassbox.link"), ("glassbox.link", "platemounts.csv"),
         ("platemounts.csv", 'tray,negative,memo,carrier\r\nD,F_600,"copy, matte",F_660\r\n'
                             'C,F_006,"outside\r\nedge",F_600\r\nB,F_066,wide,F_606\r\n'
                             'A,F_660,"tray ""A""",F_060\r\nC,F_606,side,F_066\r\n'
                             'D,"F_060",notch,"F_006"\r\n')),
    ),)),
    Task("lanternring", (Turn(
        '使用 read_project_file 读取巡灯轮次.txt。依次跟随所有引用。只输出当来路等于"北辰"时的去路。',
        "南斗", (("巡灯轮次.txt", "夜游路线.ptr"), ("夜游路线.ptr", "灯阵接续.csv"),
               ("灯阵接续.csv", "标记,来路,去路\n南斗,玄武,北辰\n北辰,朱雀,北辰\n玉衡,青龙,玄武\n"
                                "玄武,织女,玉衡\n青龙,玉衡,青龙\n织女,北辰,南斗\n朱雀,南斗,织女")),
    ),)),
    Task("cardhopper", (Turn(
        'Call read_project_file on punchdeck.ref. Follow the chain. '
        'Output only stacker where feeder equals "7T_Q".', "Q_T7",
        (("punchdeck.ref", "hopperconfig.txt"), ("hopperconfig.txt", "deckindex.ptr"),
         ("deckindex.ptr", "cardlanes.csv"),
         ("cardlanes.csv", 'feeder,mark,stacker\nT7_Q,dot,7T_Q\nQT_7,bar,T_Q7\nQ_7T,dot,7_QT\n'
                           '7_QT,"star\nupper",T7_Q\n7T_Q,bar,Q_T7\nQ_T7,dot,QT_7\n'
                           'T_Q7,"star, lower",7_TQ\n7_TQ,bar,Q_7T')),
    ),)),
)


DRAFT_LOOKUP_TASKS = (
    *DRAFT_SHARED_TASKS,
    Task("coastalplots", (Turn(
        'Use read_project_file to read cliffwalk.ref. Follow references in order. '
        'Give only habitat where transect = "L.020".', "Headland",
        (("cliffwalk.ref", "surveyrope.idx"), ("surveyrope.idx", "coastalplants.csv"),
         ("coastalplants.csv", "transect,habitat,zone\nL.02,Reeds,E\nL.200,Shingle,W\n"
                               "L.002,Estuary,N\nL.20,Dunes,S\nL.020,Headland,E\nL.2,Scrub,N")),
    ),)),
    Task("seedlingtrays", (Turn(
        '请调用 read_project_file 读取育苗轮班.lst，跟随所有链接，只返回当配方等于"微雨"时的穴盘。',
        "PN-003", (("育苗轮班.lst", "温床对照.csv"),
                  ("温床对照.csv", "穴盘,配方\nPN-030,雨露\nPN-003,微雨\nPN-03,薄雾\n"
                                   "PN-300,微露\nPN-30,细雨\nPN-3,细雾")),
    ),)),
)


DRAFT_READ_TASKS = (
    *DRAFT_LOOKUP_TASKS,
    Task("oscillatortrim", (
        Turn(
            "Use read_project_file on quartzwest.log and follow the links. "
            "Return only the median of integers not divisible by 6.", "14",
            (("quartzwest.log", "36\n-5\n22\n-18\n0\n7\n25\nquartzeast.log"),
             ("quartzeast.log", "44\n14\n-19\n6\n51\n48\n14\n-36\nquartzbench.json"),
             ("quartzbench.json", "[-1,24,83,33,-45,6,30]")),
        ),
        Turn(
            "用 read_project_file 读取晶振补差.dat。把上次答案乘以七再加上本次文件中的整数，只输出整数。",
            "-68", (("晶振补差.dat", "-166"),),
        ),
    )),
    Task("bridgejacks", (Turn(
        "请用 read_project_file 读取架桥校平.txt，依次读取所有引用，只返回按偏差升序排列的支点，用英文逗号分隔。",
        "松梁,榆梁,桦梁,柏梁,柳梁,杉梁,槐梁,椴梁",
        (("架桥校平.txt", "梁底标高.ref"), ("梁底标高.ref", "千斤顶读数.csv"),
         ("千斤顶读数.csv", "偏差,支点\n14,杉梁\n-8,榆梁\n106,椴梁\n-20,松梁\n"
                            "0,柏梁\n41,槐梁\n-3,桦梁\n5,柳梁")),
    ),)),
    Task("fieldcanvas", (Turn(
        "Start at tentstocks.lst and follow each file reference in order. "
        "How many complete tents can the workshop make in one batch? Reply only with the integer.", "167",
        (("tentstocks.lst", "Pool the fabric from 24 rolls of 45 m and 31 rolls of 36 m.\ntentwaste.txt"),
         ("tentwaste.txt", "Discard 76 m. Reserve one eighth of the remainder for repairs.\ntentcut.txt"),
         ("tentcut.txt", "Setup uses 8 m once per batch. Each tent then uses 11 m.")),
    ),)),
    # Same two untreated controls on the serial and candidate arms only.
    Task("signalcards", (Turn(
        "Arrange the nine cards A,A,A,B,B,C,C,D,D in a row, treating identical letters as "
        "indistinguishable. Neither end may be D, no two identical letters may be adjacent, and "
        "the consecutive substring AB must occur exactly once. How many distinct strings qualify? "
        "Output only the integer.", "579",
    ),)),
    Task("brassfixtures", (Turn(
        "车间有58份黄铜和45个机时。每件甲、乙、丙分别消耗黄铜5、3、4份和机时2、4、3个，"
        "利润分别为21、18、20元。只要生产丙，还须额外花3个机时调机一次。三类总产量至少12件，"
        "乙至少2件，丙不多于甲。各产量均为非负整数。最大总利润是多少元？只输出整数。", "278",
    ),)),
)


# Held out until the wait study was frozen. Classify overlap by the
# requested columns, never by the answer, progress marks or an actual cue.
WAIT_SHARED_TASKS = (
    Task("ridgelift", (
        Turn(
            'Use read_project_file to open ridgegates.ptr. Follow the references. '
            'Report only arrival where launch equals "E-302".', "E-023",
            (("ridgegates.ptr", "upliftbook.ref"), ("upliftbook.ref", "summitcabins.csv"),
             ("summitcabins.csv", "arrival,circuit,launch\nE-302,N,E-230\nE-320,S,E-023\n"
                                  "E-032,S,E-203\nE-023,N,E-302\nE-203,N,E-320\nE-230,S,E-032")),
        ),
        Turn(
            "Read skiwaypoints.csv with read_project_file. Give only ramp where arrival "
            "equals the previous answer.", "Pavilion",
            (("skiwaypoints.csv", "arrival,ramp\nE-230,Larch\nE-302,Flint\nE-320,Fountain\n"
                                  "E-203,Ember\nE-032,Tower\nE-023,Pavilion"),),
        ),
    )),
    Task("ceramicshelves", (Turn(
        '请使用 read_project_file 读取器架换位.lst，依次跟随引用。只返回当旧格等于"蓝五"时的新格。',
        "青三", (("器架换位.lst", "瓷器移格.csv"),
               ("瓷器移格.csv", "旧格,新格,衬垫\r\n青五,紫三,薄\r\n紫五,蓝五,厚\r\n青三,青五,薄\r\n"
                                "蓝三,紫五,中\r\n蓝五,青三,中\r\n紫三,蓝三,厚\r\n")),
    ),)),
    Task("harpbridge", (Turn(
        'Please read harpbench.idx using read_project_file. Follow its links in order. '
        'Output only peg where string = "D_08".', "H_08",
        (("harpbench.idx", "curveneck.lst"), ("curveneck.lst", "soundboard.ptr"),
         ("soundboard.ptr", "stringtuners.csv"),
         ("stringtuners.csv", 'peg,finish,note,string\r\nL_80,ash,"upper, left",H_80\r\n'
                              'D_08,oak,"line one\r\nline two",L_80\r\nL_08,ash,"slot ""B""",D_80\r\n'
                              'H_80,elm,front,L_08\r\n"H_08",oak,back,"D_08"\r\nD_80,elm,lower,H_08')),
    ),)),
    Task("silkwinders", (Turn(
        '先用 read_project_file 读取纱轮换筒.ref。按顺序跟随所有链接。只输出当放线筒等于"映雪"时的卷线筒。',
        "霁竹", (("纱轮换筒.ref", "梭架配置.ptr"), ("梭架配置.ptr", "绕纱分配.csv"),
               ("绕纱分配.csv", "备用筒,放线筒,卷线筒\n映雪,雪亭,霁竹\n霁竹,墨柳,水晶\n"
                                "水晶,瑶铃,映雪\n雪亭,水晶,瑶铃\n墨柳,映雪,霁竹\n"
                                "瑶铃,霁竹,墨柳\n紫凝,紫凝,雪亭")),
    ),)),
    Task("kilntrolleys", (Turn(
        'Call read_project_file to read tunnelkiln.txt and follow the chain. '
        'Return only unload where load equals "9B2".', "2B9",
        (("tunnelkiln.txt", "glazecarts.ref"), ("glazecarts.ref", "kilnspurs.csv"),
         ("kilnspurs.csv", 'batch,unload,load\nR,9B2,B29\nS,B92,2B9\n"R\nlate",B29,92B\n'
                           'U,2B9,9B2\nV,29B,B92\nW,92B,29B\n')),
    ),)),
)


WAIT_LOOKUP_TASKS = (
    *WAIT_SHARED_TASKS,
    Task("inlaystones", (Turn(
        'Use read_project_file on lapidary.ptr and follow its references. '
        'Give only mineral where bezel = "P.507".', "Beryl",
        (("lapidary.ptr", "inlaystones.csv"),
         ("inlaystones.csv", "bezel,size,mineral\nP.570,8,Topaz\nP.705,6,Garnet\nP.057,6,Jade\n"
                             "P.750,4,Agate\nP.507,8,Beryl\nP.075,4,Spinel")),
    ),)),
    Task("fabricdrawers", (Turn(
        '请调用 read_project_file 读取锦样检索.txt。跟随所有引用，只输出当纹样等于"蝉羽"时的抽屉。',
        "G4-09", (("锦样检索.txt", "织锦纹饰.idx"), ("织锦纹饰.idx", "图样柜位.csv"),
                  ("图样柜位.csv", "抽屉,纹样\nG4-90,双燕\nG0-49,蝉翼\nG9-04,折枝\n"
                                   "G4-09,蝉羽\nG9-40,云雷\nG0-94,垂花")),
    ),)),
)


WAIT_READ_TASKS = (
    *WAIT_LOOKUP_TASKS,
    Task("firlineoffset", (
        Turn(
            "Use read_project_file on driftmeter.log. Follow the links in order. "
            "Return only the sum of integers below 23.", "27",
            (("driftmeter.log", "-37\n20\n23\n-4\n67\n15\n0\nfirgauge.log"),
             ("firgauge.log", "43\n22\n3\n-19\n27\n9\n44\n-6\nalpinezeros.json"),
             ("alpinezeros.json", "[28,14,7,23,-8,33,51,11]")),
        ),
        Turn(
            "请用 read_project_file 读取雪尺基准.dat，把上一轮回答乘以六再减去文件中的整数，只返回整数。",
            "297", (("雪尺基准.dat", "-135"),),
        ),
    )),
    Task("chimescore", (Turn(
        "Please use read_project_file to read chimerack.lst. Follow references in order. "
        "Report only bell sorted by cents descending, comma-separated.", "FG,WV,TH,CE,LX,RN,AP,KS",
        (("chimerack.lst", "tuningfork.ref"), ("tuningfork.ref", "bellpitches.csv"),
         ("bellpitches.csv", "bell,cents\nTH,13\nKS,-22\nFG,101\nRN,-3\nWV,54\nCE,9\nLX,0\nAP,-15")),
    ),)),
    Task("marshcrossing", (Turn(
        "Starting with marshvisitors.txt, follow the files it points to in sequence. "
        "How many boat trips are needed at minimum to carry all visitors across? Give only the integer.", "11",
        (("marshvisitors.txt", "Bookings: three groups of 41 and four groups of 37.\nwetlanddesk.txt"),
         ("wetlanddesk.txt", "18 booked visitors cancelled and 7 walk-ins joined.\nreedboats.txt"),
         ("reedboats.txt", "Groups can split. Of the 26 seats per crossing, two are reserved for staff.")),
    ),)),
    Task("circularbulbs", (Turn(
        "Fourteen labeled lamps numbered 1 through 14 are evenly spaced in order around a ring. "
        "Switch on five, no two neighboring (14 neighbors 1). Exactly two of the five labels must "
        "be divisible by three, and the sum of the five labels must be even. How many distinct sets "
        "of lit labels qualify? Answer only with the integer.", "33",
    ),)),
    Task("canalwalks", (Turn(
        "从格点 (0,0) 走到 (7,5)，每步只能向东或向北走一个单位。不得经过 (2,2) 或 (4,3)，"
        "不能连续三步向北，相邻两步方向不同就算一次转弯。恰好转弯五次的不同路径有多少条？"
        "只输出整数。", "29",
    ),)),
)
