"""Makes an upscaling network ready for make_pack.py. Usage: export.py <network> <file.onnx> [tile size, 192]"""
import sys

import torch
from spandrel import ModelLoader

network = ModelLoader('cpu').load_from_file(sys.argv[1]).model.eval()
size = int(sys.argv[3]) if len(sys.argv) > 3 else 192
torch.onnx.export(network, torch.rand(1, 3, size, size), sys.argv[2], opset_version=17, input_names=['x'],
                  output_names=['y'], dynamo=False)
