package switchvault
import "embed"

//go:embed web/*.js web/*.css web/*.html web/*.svg
var Assets embed.FS
