package main

import (
	"strconv"
	"strings"
	"unicode/utf8"
)

// 保留无参数时的数组响应。分页时先筛选，再按行号倒序取下一批，
// 避免页面间新增分块请求造成重复或漏读。游标以字符串传输。
func (c *call) logs() any {
	q := c.r.URL.Query()
	if len(q) == 0 {
		return c.rows("SELECT * FROM audit ORDER BY rowid DESC LIMIT 300")
	}
	for k, values := range q {
		check((k == "q" || k == "limit" || k == "before") && len(values) == 1, "日志查询参数无效")
	}
	term := strings.TrimSpace(q.Get("q"))
	check(utf8.ValidString(term) && utf8.RuneCountInString(term) <= 128 && !strings.ContainsAny(term, "\x00\r\n"), "搜索内容最多 128 个字符")
	limit := 50
	if q.Has("limit") {
		n, err := strconv.Atoi(q.Get("limit"))
		check(err == nil && n >= 1 && n <= 100, "每页应为 1 到 100 条")
		limit = n
	}
	query := "SELECT rowid AS cursor,createdAt,actor,action,status,requestId FROM audit WHERE 1=1"
	var args []any
	if q.Has("before") {
		before, err := strconv.ParseInt(q.Get("before"), 10, 64)
		check(err == nil && before > 0, "日志翻页位置无效")
		query += " AND rowid < ?"
		args = append(args, before)
	}
	if term != "" {
		// 用字面子串匹配任务号、请求号、身份、操作和 HTTP 状态。% 和 _ 不是通配符。
		query += " AND instr(lower(action || ' ' || requestId || ' ' || actor || ' ' || status), lower(?)) > 0"
		args = append(args, term)
	}
	items := c.rows(query+" ORDER BY rowid DESC LIMIT ?", append(args, limit+1)...)
	next := ""
	if len(items) > limit {
		items = items[:limit]
		next = strconv.FormatInt(items[limit-1]["cursor"].(int64), 10)
	}
	for _, item := range items {
		delete(item, "cursor")
	}
	return M{"items": items, "next": next}
}
