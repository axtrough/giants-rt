"""Makes an upscaling network ready for make_pack.py. Usage: export.py <network> <file.onnx>"""
import sys

import torch
from spandrel import ModelLoader

network = ModelLoader('cpu').load_from_file(sys.argv[1]).model.eval()
torch.onnx.export(network, torch.rand(1, 3, 192, 192), sys.argv[2], opset_version=17, input_names=['x'],
                  output_names=['y'], dynamo=False)
