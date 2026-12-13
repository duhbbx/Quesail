cask "quesail" do
  arch arm: "Arm", intel: "Intel"

  version "0.59.39"
  sha256 :no_check

  url "https://github.com/duhbbx/Quesail/releases/download/v#{version}/Quesail-#{version}-macOS-#{arch}-Portable.zip"
  name "Quesail"
  desc "Cross-platform database and infrastructure workbench with AI assistant and MCP server"
  homepage "https://github.com/duhbbx/Quesail"

  livecheck do
    url :url
    strategy :github_latest
  end

  depends_on macos: ">= :monterey"

  app "Quesail.app"
  binary "#{appdir}/Quesail.app/Contents/MacOS/quesail-cli", target: "quesail-cli"

  zap trash: [
    "~/Library/Application Support/Quesail",
    "~/Library/Caches/Quesail",
    "~/Library/Logs/Quesail",
    "~/Library/Preferences/app.quesail.database.plist",
  ]
end
