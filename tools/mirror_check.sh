#!/bin/sh
# mirror_check.sh —— 对比 GitLab 主源与 GitHub 镜像的分支 / 标签是否一致
#
# 用法：
#   GITHUB_URL=git@github.com:<owner>/fw3-agent-os.git sh tools/mirror_check.sh
#   GITHUB_URL=https://github.com/<owner>/fw3-agent-os.git sh tools/mirror_check.sh
#
# 可选：
#   GL_URL=...      覆盖主源地址（默认 git@jihulab.com:fw32/fw3-agent-os.git）
#   ONLY=refs/heads 只比分支；ONLY=refs/tags 只比标签
#
# 退出码：0 全部一致；1 有差异或缺失；2 参数/网络错误
set -u

GL_URL=${GL_URL:-git@jihulab.com:fw32/fw3-agent-os.git}
GITHUB_URL=${GITHUB_URL:-}
ONLY=${ONLY:-refs/heads refs/tags}

if [ -z "$GITHUB_URL" ]; then
    echo "用法: GITHUB_URL=git@github.com:<owner>/fw3-agent-os.git sh tools/mirror_check.sh" >&2
    echo "  可选: GL_URL=<主源地址> ONLY='refs/heads' 或 'refs/tags'" >&2
    exit 2
fi

tmp=$(mktemp -d 2>/dev/null) || tmp=/tmp/mirror_check.$$
mkdir -p "$tmp" || exit 2
trap 'rm -rf "$tmp"' EXIT INT TERM

dump() { # $1=url $2=outfile
    if ! git ls-remote --heads --tags "$1" >"$2.raw" 2>"$2.err"; then
        echo "无法访问: $1" >&2
        sed 's/^/  /' "$2.err" >&2
        return 1
    fi
    # 去掉 ^{} 的 peeled tag 行，只留 ref 名与 sha
    awk '$2 !~ /\^\{\}$/ {print $2, $1}' "$2.raw" | sort -k1,1 >"$2"
    return 0
}

echo "主源 : $GL_URL"
echo "镜像 : $GITHUB_URL"
echo

dump "$GL_URL" "$tmp/gl" || exit 2
dump "$GITHUB_URL" "$tmp/gh" || exit 2

# 按 ONLY 过滤
: >"$tmp/gl.f"
: >"$tmp/gh.f"
for p in $ONLY; do
    grep "^$p/" "$tmp/gl" >>"$tmp/gl.f" 2>/dev/null
    grep "^$p/" "$tmp/gh" >>"$tmp/gh.f" 2>/dev/null
done
sort -k1,1 "$tmp/gl.f" >"$tmp/gl.s"
sort -k1,1 "$tmp/gh.f" >"$tmp/gh.s"

join -j1 -a1 -a2 -e "<缺失>" -o 0,1.2,2.2 "$tmp/gl.s" "$tmp/gh.s" >"$tmp/j" 2>/dev/null || {
    echo "join 失败（可能是 shell 不支持），改用逐条比对" >&2
    cp "$tmp/gl.s" "$tmp/j"
}

printf '%-46s %-11s %-11s %s\n' "REF" "GITLAB" "GITHUB" "状态"
printf '%s\n' "------------------------------------------------------------------------------"

ok=0
bad=0
while read -r ref gsha hsha; do
    [ -z "$ref" ] && continue
    gs=$(printf '%s' "$gsha" | cut -c1-10)
    hs=$(printf '%s' "$hsha" | cut -c1-10)
    if [ "$gsha" = "$hsha" ] && [ "$gsha" != "<缺失>" ]; then
        state="OK"
        ok=$((ok + 1))
    elif [ "$hsha" = "<缺失>" ]; then
        state="GitHub 缺少"
        bad=$((bad + 1))
    elif [ "$gsha" = "<缺失>" ]; then
        state="GitLab 缺少"
        bad=$((bad + 1))
    else
        state="SHA 不同"
        bad=$((bad + 1))
    fi
    printf '%-46s %-11s %-11s %s\n' "$ref" "$gs" "$hs" "$state"
done <"$tmp/j"

echo
echo "一致 $ok 项，异常 $bad 项"
if [ "$bad" -eq 0 ]; then
    echo "结论：镜像与主源完全一致。"
    exit 0
fi
echo "结论：存在差异。先看 GitLab 页面 Settings → Repository → Mirroring 的 Last update 与错误提示；"
echo "      不要直接强推覆盖，先确认是同步延迟（免费版最长 5 分钟）还是真的分叉。"
exit 1
