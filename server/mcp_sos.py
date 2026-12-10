# mcp_sos.py
from mcp.server.fastmcp import FastMCP
import urllib.request
import json
import logging

# 由于 MCP 管道会使用标准输入输出传输数据，我们不能使用 print，而是要用 logging 输出调试信息
logging.basicConfig(level=logging.INFO, format='%(asctime)s - %(name)s - %(levelname)s - %(message)s')
logger = logging.getLogger('mcp_sos')

# 创建一个名为 "RescueCommandCenter" 的 MCP 服务器
mcp = FastMCP("RescueCommandCenter")

@mcp.tool()
def check_sos_status() -> dict:
    """检查当前是否有人遭遇危险或发出SOS求救信号。当用户询问“现在有没有人发生危险”、“有没有求救信号”等问题时，务必调用此工具！"""
    logger.info("Executing check_sos_status tool...")
    try:
        req = urllib.request.Request("http://localhost:8000/api/data")
        with urllib.request.urlopen(req) as response:
            import time
            data = json.loads(response.read().decode())
            nodes = data.get("nodes", {})
            
            danger_nodes = []
            resolved_nodes = []
            offline_nodes = []
            for node_id, node_data in nodes.items():
                # 如果这个节点发出了SOS，并且是在最近 5 分钟内 (300秒) 发出的
                if node_data.get("sos") == 1 and (time.time() - node_data.get("timestamp", 0)) < 300:
                    danger_nodes.append(node_id)
                # 如果这个节点刚刚解除危险 (十分钟内)
                elif node_data.get("recently_resolved") and (time.time() - node_data.get("resolved_time", 0)) < 600:
                    resolved_nodes.append(node_id)

                # 失联：超过 60 s 没有任何上报（工牌摘掉、关机、或掉出覆盖）
                if node_data.get("online") is False:
                    offline_nodes.append(node_id)

            offline_text = ""
            if offline_nodes:
                offline_text = (f"另外，【{', '.join(offline_nodes)}】已超过 1 分钟没有上报，"
                                f"可能是设备离网或人员失去意识，请确认。")

            if danger_nodes:
                result_text = f"警告：发现紧急情况！【{', '.join(danger_nodes)}】正在遭遇危险并按下了SOS按钮！请立即调度救援！"
                if resolved_nodes:
                    result_text += f"另外，刚刚【{', '.join(resolved_nodes)}】遇到了危险，但现在已经安全了。"
                if offline_text:
                    result_text += offline_text
                return {"success": True, "result": result_text}
            elif resolved_nodes or offline_nodes:
                result_text = "目前没有人正在求救。"
                if resolved_nodes:
                    result_text += f"刚刚【{', '.join(resolved_nodes)}】遇到了危险，现在已经确认解除并恢复安全。"
                if offline_text:
                    result_text += offline_text
                return {"success": True, "result": result_text}
            else:
                return {"success": True, "result": "安全：目前所有人员安全，未收到任何有效的SOS求救信号。"}
                
    except Exception as e:
        logger.error(f"Failed to connect to rescue command center: {e}")
        return {"success": False, "result": f"无法连接到救援指挥舱系统，错误信息：{e}"}

if __name__ == "__main__":
    mcp.run(transport="stdio")
